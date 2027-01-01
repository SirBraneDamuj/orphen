#include "runtime/port_runtime.h"

#include "ported/entity/party_follower.h"


#include "harness/flat_bin_archive.h"
#include "ported/movie/original_movie_session.h"

#include "runtime/psm2_ground_query.h"
#include "ported/entity/entity_collision.h"
#include "ported/entity/original_entity_sound.h"
#include "ported/entity/original_hit_test.h"
#include "ported/entity/original_battle_logo.h"
#include "ported/entity/original_field_hp_gauge.h"
#include "ported/entity/original_element_object.h"
#include "ported/entity/original_health_bar.h"
#include "ported/entity/original_summon_stage.h"
#include "ported/entity/entity_path_follow.h"
#include "ported/entity/original_mast_boss.h"
#include "ported/model/psc3_model.h"
#include "ported/psm2/psm2_collision_groups.h"
#include "ported/psm2/psm2_uv_animation.h"
#include "ported/model/psc3_skeleton.h"
#include "ported/model/entity_animation.h"
#include "ported/script/object_registers.h"
#include "ported/player/original_game_over.h"
#include "ported/player/original_interaction.h"
#include "ported/psm2/decoded_psm2_loader.h"
#include "ported/scene/title_screen.h"

#include <cmath>
#include <iomanip>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include <algorithm>
#include <iostream>
#include <map>
#include <span>

namespace orphen::port
{
  namespace
  {

    constexpr std::uint32_t kHarnessFrameCounterAddress = 0x00001000;
    constexpr float kRadiansToDegrees = 57.2957795f;
    // FUN_0022a360:22 seeds DAT_0032538c to 0x42000000. The scene block and
    // opcode 0xB8 both override it; a scene carrying neither runs at this.
    constexpr float kDAT_0032538c_defaultDrawDistance = 32.0f;
    // DAT_00352470, the size of one puff in FUN_002262C0's landing ring.
    constexpr float kDAT_00352470_landingDustSize = 0.400000005960464f;

    // FUN_00237fc0:65-68, the caption a control-code 0x15 menu keeps in the
    // corner. Message 0x28 of SCR.BIN resource 1 is "Press <Cross> to Select";
    // the 0xFE in it is the button-icon escape FUN_00231DA0 resolves. It is
    // right-aligned to entry x 0x130 -- screen 624 -- at entry y -0xA4, which
    // is screen 388, and measured and drawn on a 0x14 by 0x16 cell.
    constexpr std::size_t kChoiceCaptionMessage = 0x28;
    constexpr int kChoiceCaptionRightEdge = 0x130;
    constexpr int kChoiceCaptionY = -0xA4;
    constexpr int kChoiceCaptionCell = 0x14;
    constexpr int kChoiceCaptionCellHeight = 0x16;

    std::string formatNumber(float value, int precision = 2)
    {
      std::ostringstream stream;
      stream << std::fixed << std::setprecision(precision) << value;
      return stream.str();
    }

    const char *actorHandlerSourceName(orphen::ported::entity::ActorHandlerSource source)
    {
      using Source = orphen::ported::entity::ActorHandlerSource;
      switch (source)
      {
      case Source::Streamed: return "streamed";
      case Source::Shared: return "shared";
      case Source::Secondary: return "secondary";
      case Source::Tertiary: return "tertiary";
      case Source::Primary: return "primary";
      case Source::None:
      default: return "none";
      }
    }

  } // namespace

  void PortRuntime::initialize(const PortRuntimeConfig &config)
  {
    // +0x168 lives inside the 0x1D8-byte slot in the original, so every clear of
    // an entity clears it. The port stores it beside the pool rather than in it;
    // handing the pool the table restores that shared lifetime.
    entityPool_.setBoneOverrideTable(DAT_004a7e00_boneOverrides_.data(),
                                     DAT_004a7e00_boneOverrides_.size());

    // FUN_00265EC0's script hook, for an entity with +0x02 bit 0x8000. Mode 9
    // goes to the scene module first; FUN_0025B9A8 is then two statements,
    //
    //   iGpffffb0d4 = psGpffffb79c;          // select the dying entity
    //   FUN_0025BC68(base + header word 4);
    //
    // and runEntryForEntity is exactly that. s03_e001 sets the bit on its
    // burnable block, whose word-4 body reopens the floor the block stood on.
    //
    // Not reproduced: FUN_0025BC68 keeps its program counter in the global
    // pbGpffffbd60, so a teardown reached from *inside* a running script --
    // opcode 0x5C on a hooked entity -- leaves the outer run resuming wherever
    // word 4 ended. The port's program counter is per-run, so the outer run
    // resumes cleanly, though still selecting the dead entity as it should. No scene yet tears down a hooked entity
    // from script.
    entityPool_.setFUN_0025b9a8_teardownHook(
        [this](std::size_t slot)
        {
          FUN_0032536c_scene_module(9);
          sceneScript_.runEntryForEntity(orphen::ported::script::SceneScriptEntry::ActorStateSecondary,
                                         scriptEnvironment(),
                                         scriptTrace_,
                                         slot);
          reportTickHalt("entity teardown (header word 4)");
        });

    // Bind before reset: the lead player is pool slot 0, so the controller must
    // already be writing there when resetToMap places it.
    leadPlayer_.bindEntity(entityPool_.leadPlayer());
    leadPlayer_.bindEntityPool(entityPool_, 0);
    leadPlayer_.bindPushOutGate(&DAT_003555b4_frameCounter_, &DAT_003555d0_collisionGroupMoved_);
    leadPlayer_.bindDeathLatch(&cGpffffb6d0_deathLatch_);
    leadPlayer_.setScriptedStateStep(
        [this](std::uint32_t frameTicks) { return stepScriptedPlayerState(frameTicks); });
    // The player reaches the sound engine through the same callback an actor
    // behaviour does, so FUN_00256ff8's footsteps are not a special case.
    leadPlayer_.setSoundPlayer(
        [this](std::uint16_t cue, const orphen::ported::entity::OriginalEntity &at)
        { soundEngine_.FUN_00267d38_play_at(cue, at.positionX20, at.positionZ24, at.positionY28); });

    // FUN_00256130's two pool-side operations. They live here rather than in
    // the controller because the blade needs the entity pool, the descriptor
    // table, the player's bone palette and the light table, and the controller
    // is bound to slot 0 alone.
    orphen::ported::player::OriginalActionEffectHooks actionHooks;
    actionHooks.spawnSwordBlade = [this]() -> std::int32_t
    {
      // The spawn reads no timing, only the pool, the descriptors, the bone
      // roles and the light table, so the nominal tick is enough here.
      return orphen::ported::entity::FUN_00256130_spawn_sword_effect(
          entityPool_.leadPlayer(), 0, actorEnvironment(orphen::ported::kNominalFrameTicks));
    };
    actionHooks.retireSwordBlade = [this](std::int32_t slot)
    {
      // The original's guard is `*effect == 0x42` on the raw pointer at +0x198:
      // a slot that has been recycled since is left alone.
      if (slot < 0 || static_cast<std::size_t>(slot) >= entityPool_.slotCount())
      {
        return;
      }
      auto &effect = entityPool_.slot(static_cast<std::size_t>(slot));
      if (effect.typeId00 != orphen::ported::player::kSwordEffectTypeId)
      {
        return;
      }
      // FUN_00225bc8(effect, 2): the dissipate animation.
      effect.animationA0 = 2;
      effect.stateResetA4 = 999;
      effect.previousSubstateA2 = 0xffff;
      effect.flags06 = static_cast<std::uint16_t>(effect.flags06 & 0xff38);
      effect.timelineCursorA8 = 0;
    };

    // FUN_002562b0's three. The hand point is the lead's role-4 bone -- the
    // right hand -- plus DAT_0031e0a8, and all three share it.
    const auto castHandPoint = [this]() -> orphen::ported::psm2::Vec3
    {
      // DAT_0031e0a8, read out of the EE dump.
      constexpr orphen::ported::psm2::Vec3 kDAT_0031e0a8{0.0709999949f, -0.00999999978f,
                                                         -0.105999976f};
      const auto environment = actorEnvironment(orphen::ported::kNominalFrameTicks);
      const std::size_t bone =
          environment.FUN_0020dd78_bone_for_role ? environment.FUN_0020dd78_bone_for_role(0, 4) : 0;
      return environment.FUN_0020dc88_bone_point
                 ? environment.FUN_0020dc88_bone_point(0, bone, kDAT_0031e0a8)
                 : orphen::ported::psm2::Vec3{};
    };

    actionHooks.spawnMagicProjectile = [this, castHandPoint]() -> std::int32_t
    {
      return orphen::ported::entity::FUN_002d2e00_spawn_magic_projectile(
          entityPool_.leadPlayer(), castHandPoint(),
          actorEnvironment(orphen::ported::kNominalFrameTicks));
    };

    actionHooks.launchMagicProjectile = [this](std::int32_t slot) -> bool
    {
      if (slot < 0 || static_cast<std::size_t>(slot) >= entityPool_.slotCount())
      {
        return false;
      }
      auto &projectile = entityPool_.slot(static_cast<std::size_t>(slot));
      if (projectile.typeId00 != orphen::ported::player::kMagicProjectileTypeId)
      {
        return false;
      }
      projectile.state60 = 1;
      // +0x04 bit 0x100 off: the physics pass owns it from here.
      projectile.halfword04 = static_cast<std::uint16_t>(projectile.halfword04 & 0xfeffu);
      return true;
    };

    actionHooks.holdMagicProjectileAtHand = [this, castHandPoint](std::int32_t slot)
    {
      if (slot < 0 || static_cast<std::size_t>(slot) >= entityPool_.slotCount())
      {
        return;
      }
      auto &projectile = entityPool_.slot(static_cast<std::size_t>(slot));
      if (projectile.typeId00 != orphen::ported::player::kMagicProjectileTypeId ||
          projectile.state60 != 0)
      {
        return;
      }
      const orphen::ported::psm2::Vec3 hand = castHandPoint();
      projectile.positionX20 = hand.x;
      projectile.positionZ24 = hand.y;
      projectile.positionY28 = hand.z;
    };

    // States 0x1E..0x23 reach the pool the way an actor behaviour does.
    actionHooks.actorEnvironment = [this](std::uint32_t frameTicks)
    {
      auto environment = actorEnvironment(frameTicks);
      environment.currentSlot = 0;
      return environment;
    };

    leadPlayer_.setActionEffectHooks(std::move(actionHooks));

    // FUN_00251ED8's hit reaction reaches three things outside slot 0.
    leadPlayer_.setLightTable(&sceneScript_.state().DAT_00343888_lights);
    leadPlayer_.setCameraReleaseHook([this] { fieldCamera_.FUN_00217e18_release_manual_camera(false); });

    // FUN_002262C0:592's ring. The controller owns the touchdown test; the pool
    // is the runtime's, so the spawn itself is here. DAT_00352470 is 0.4, and
    // the actor's own +0x54 is passed for both the x jitter and the ring radius
    // with no y jitter -- one outer step of five puffs, each living 5..35
    // frames.
    leadPlayer_.setLandingDustHook(
        [this](float x, float y, float z, float radius, bool lit)
        {
          DAT_00355a9c_dust_.FUN_00219af0_spawn_impact(
              x, y, z, kDAT_00352470_landingDustSize, radius, 0.0f, radius, 0x1E, 1, 5, 0, lit,
              [this] { return FUN_00216868_random(); });
        });
    // FUN_00251ED8:60-71 and FUN_00255E40, the terrain hazard: the camera
    // sub-mode the entry parks and the respawn restores, the water line a
    // class-1 surface measures against, and the respawn itself.
    {
      orphen::ported::player::OriginalPlayerController::TerrainHazardHooks hazard;
      hazard.cameraSubMode = [this] { return fieldCamera_.cGpffffb6e1_subMode(); };
      hazard.setCameraSubMode = [this](std::uint8_t mode)
      { fieldCamera_.cGpffffb6e1_setSubMode(mode); };
      hazard.DAT_003556fc_waterLine = [this]
      { return sceneScript_.state().DAT_003556fc_effectGroundZ; };
      leadPlayer_.setTerrainHazardHooks(std::move(hazard));
      leadPlayer_.setDeathRespawnHook([this] { FUN_00255e40_respawn_from_hazard(); });
    }
    leadPlayer_.setDeathHook(
        [this]
        {
          // FUN_00251ED8:127, cGpffffb6d0. Nothing pauses or opens a menu once
          // the lead is dead.
          cGpffffb6d0_deathLatch_ = true;
          // FUN_00265EC0(0x58CD70): the field HP gauge goes with the player.
          orphen::ported::entity::FUN_00265ec0_destroy_entity(
              orphen::ported::entity::kDAT_0058cd70_fieldHpGaugeSlot, entityPool_,
              &sceneScript_.state().DAT_00343888_lights);
          // **The game-over music is loaded here, not by the scene.**
          // FUN_00205938(7, 0x2F, 0) replaces slot 7's bank with category 2
          // record 47 -- SND.BIN resource 133, a 2080-byte sequence -- and
          // leaves it stopped; FUN_00255820's FUN_002063C8(7, 0xF, 1000) is
          // what starts and ramps it half a second later. Without this the ramp
          // brings up whatever the scene left in slot 7, and in s01_e024 that is
          // resource 264: a sample bank whose sequence is seventeen bytes, a
          // program change and an end-of-track. It starts, ends on the next
          // event and is silent, which is why the game over had no music.
          FUN_00205938_load_music_slot(7, 0x2F, false);
          // FUN_00206260(0, 0x19, 0) and FUN_00206260(1, 0x19, 0): both the
          // scene's own music slots ramp down over 0x19.
          soundEngine_.FUN_00206260_ramp_down_slot(0, 0x19, 0);
          soundEngine_.FUN_00206260_ramp_down_slot(1, 0x19, 0);
        });

    // ---- states 0x1A and 0x1B, the game over -----------------------------
    // Everything FUN_00255820 and FUN_002559E8 touch that is not pool slot 0.
    // See ported/player/original_game_over.h; the short version is that the
    // death is an ordinary knockback and *this* is what the room does about it.
    {
      orphen::ported::player::GameOverHooks gameOver;
      gameOver.DAT_0058beb0_pool = &entityPool_;
      gameOver.DAT_00343888_lights = &sceneScript_.state().DAT_00343888_lights;
      gameOver.DAT_00355700_globalFadeCap = &DAT_00355700_globalFadeCap_;
      gameOver.DAT_0035566c_ambient = &sceneScript_.state().uGpffffb6fc_globalRgb;
      gameOver.DAT_00355670_lightColour = &sceneScript_.state().uGpffffb700_vectorRgb;
      gameOver.DAT_00355674_fogColour = &sceneScript_.state().uGpffffb704_color1;
      gameOver.DAT_003439c8_lightDirection = sceneScript_.state().DAT_003439c8_vector;
      gameOver.DAT_00343a10_sunOffsetZ = &sceneScript_.state().DAT_00343a08_sunOffset[2];
      gameOver.applySceneEnvironment = [this] { applySceneEnvironment(); };

      gameOver.FUN_00265ec0_release = [this](std::size_t slot)
      {
        orphen::ported::entity::FUN_00265ec0_destroy_entity(
            slot, entityPool_, &sceneScript_.state().DAT_00343888_lights);
      };

      gameOver.FUN_002d36f8_install_dust = [this]
      {
        DAT_00355620_particles_.FUN_002d36f8_install_game_over_dust(
            [this] { return FUN_00216868_random(); });
      };

      // FUN_002218F0(-1) and the six uGpffffad38..ad4c gates. Selectors 1, 2 and
      // 5 are the three pools the port has; the other three are unported, so this is
      // the whole of "every weather pool stops" that there is to do.
      gameOver.stopEffectPools = [this]
      {
        DAT_00355b80_gather_.FUN_002218f0_release(
            -1, &DAT_00355b74_hitSparks_.DAT_00355b7c_activeGroupsRef());
        DAT_00355ac0_rain_.FUN_002620a8_clear_gate();
        DAT_00355ae0_snow_.FUN_002620a8_clear_gate();
        DAT_00355b50_haze_.FUN_002620a8_clear_gate();
      };

      gameOver.FUN_00255820_stage_camera = [this]
      {
        fieldCamera_.FUN_00217e18_release_manual_camera(false);
        // uGpffff8a18, 3.2 -- a little further back than the field's 3.0.
        fieldCamera_.FUN_00216968_set_follow_distance(3.2f);
        fieldCamera_.FUN_00255820_stage_game_over();
      };
      gameOver.FUN_002559e8_hold_camera = [this] { fieldCamera_.FUN_002559e8_hold_game_over(); };
      gameOver.clearFreeLook = [this] { return fieldCamera_.FUN_00255820_clear_free_look(); };

      gameOver.FUN_00255820_stage_sound = [this]
      {
        for (std::size_t slot = 0; slot < 7; ++slot)
        {
          soundEngine_.FUN_00206260_ramp_down_slot(slot, 0x32, 0);
        }
        soundEngine_.FUN_002063c8_ramp_up_slot(7, 0x0F, 1000);
      };

      gameOver.FUN_00255ce8_black_quad = [this](std::uint8_t alpha)
      { DAT_00255ce8_underlayAlpha_ = alpha; };

      // uGpffffb686 & 0x60: Circle or Cross.
      gameOver.skipRequested = [this] { return (uGpffffb686_pressedPad_ & 0x0060u) != 0; };

      gameOver.onHandOff = [this]
      {
        if (gameOverHandedOff_)
        {
          return;
        }
        gameOverHandedOff_ = true;
        std::cout << "[game over] hand-off\n";
        FUN_00237a08_return_to_title();
      };

      leadPlayer_.setGameOverHooks(std::move(gameOver));
    }

    reset();
    spawnOverride_ = config.spawnOverride;
    placedSlots_ = config.placedSlots;
    if (spawnOverride_.has_value())
    {
      spawnSourceLabel_ = "--spawn";
    }
    runScriptTick_ = config.runScriptTick;
    printActorReport_ = config.printActorReport;
    printInventoryReport_ = config.printInventoryReport;
    printBattleReport_ = config.printBattleReport;
    printSoundReport_ = config.printSoundReport;
    printRenderReport_ = config.printRenderReport;
    printGleamReport_ = config.printGleamReport;
    mapViewer_.mutableSceneLighting().applyLightFloor = config.applyLightFloor;
    mapViewer_.mutableSceneLighting().applyEntityLightFloor = config.applyEntityLightFloor;
    mapViewer_.mutableSceneLighting().applyUnlitFlag = config.applyUnlitFlag;
    drawBackgroundModels_ = config.drawBackgroundModels;
    drawHazeField_ = config.drawHazeField;
    suppressPointLights_ = config.suppressPointLights;
    poseReportSlot_ = config.poseReportSlot;
    scrDumpPath_ = config.scrDumpPath;
    battleLogo_ = config.battleLogo;
    waitMarkers_ = config.waitMarkers;
    mapViewer_.setMapBlendDisabled(config.suppressMapBlend);
    mapViewer_.setScreenSmearDisabled(config.suppressScreenSmear);
    mapViewer_.setDepthBlurDisabled(config.suppressDepthBlur);
    mapViewer_.setMapBaseSlotOnly(config.mapBaseSlotOnly);
    mapViewer_.setEntityBoundTextureOnly(config.entityBoundTextureOnly);
    if (printGleamReport_)
    {
      mapViewer_.setGleamProbeSink(&gleamProbes_);
    }
    printFrameStats_ = config.printFrameStats;
    if (printFrameStats_)
    {
      mapViewer_.setRenderStatsSink(&frameStats_);
    }
    if (config.drawDistanceOverride.has_value())
    {
      mapViewer_.setDrawDistance(*config.drawDistanceOverride);
      drawDistanceOverridden_ = true;
    }
    printScriptReport_ = config.printScriptReport;
    printGlyphReport_ = config.printGlyphReport;
    printModelReport_ = config.printModelReport;
    hideSlots_ = config.hideSlots;
    snapshotFrame_ = config.snapshotFrame;
    scenario_ = config.scenario;
    setWorkPending_ = config.hasSetWork;
    setWorkIndex_ = config.setWorkIndex;
    setWorkValue_ = config.setWorkValue;
    setWorkFrame_ = config.setWorkFrame;
    pendingEnemyHp_ = config.enemyHp;
    pendingEventFlags_ = config.setEventFlags;
    armStreamPending_ = config.hasArmStream;
    armStreamOffset_ = config.armStreamOffset;
    armStreamFrame_ = config.armStreamFrame;
    if (config.hasScrTraceRange)
    {
      scriptTrace_.setTraceRange(config.scrTraceRangeLow, config.scrTraceRangeHigh);
    }
    if (config.spellPowerScale != 1.0f)
    {
      battleParty_.setDebugSpellPowerScale(config.spellPowerScale);
      std::cout << "[battle] --spell-power-scale " << config.spellPowerScale
                << ": the player's spell power is scaled. This is a cheat, not the"
                   " shipped behaviour.\n";
    }
    loadExecutable(config);

    if (!config.decodedPsm2Path.empty())
    {
      mapViewer_.loadDecodedPsm2(config.decodedPsm2Path);
    }
    else if (!config.discRoot.empty())
    {
      mapViewer_.loadDiscSceneMap(config.discRoot, config.discScene);
    }

    // The command line's stand-in for a departure. FUN_0022B2C0 would have
    // written this pair on the way out of the previous scene; a direct load has
    // no previous scene, so --from-scene supplies it.
    if (config.hasFromScene)
    {
      DAT_00354d80_backupSection_ = static_cast<int>(config.fromScene.section);
      DAT_00354d84_backupEntry_ = static_cast<int>(config.fromScene.entry);
      pendingMapTextureSeed_ = config.fromScene;
      // A battle is entered with DAT_003551F4/F0 still naming the field scene
      // (FUN_002610A8 writes DAT_003551F8 only). The prop bank comes from that
      // pair, and it is what the scene after the battle is told it came from.
      if (config.discScene.section == kGroupEScene)
      {
        DAT_003551f4_sceneSection_ = static_cast<int>(config.fromScene.section);
        DAT_003551f0_sceneEntry_ = static_cast<int>(config.fromScene.entry);
      }
    }

    discRoot_ = config.discRoot;
    // The load below keeps whoever is in slot 0.
    entityPool_.leadPlayer().typeId00 = config.leadType;
    loadMapPropDescriptors();

    // FUN_00228e28:119. Optional, like the executable: without it the item
    // caption falls back to naming the id.
    if (!discRoot_.empty() && !itemDatabase_.load(discRoot_))
    {
      std::cout << "[items] SCR.BIN resource 1 not readable; item names unavailable\n";
    }

    // FUN_00228e28:145, then FUN_002294d0's record loop. The original runs that
    // loop on new game, keyed by DAT_0031c1f0; the port has no new-game path, so
    // it fills the table once here. Opcode 0xAC hands the record to
    // FUN_0023a518, which is where a follower's radius and height come from.
    if (!discRoot_.empty())
    {
      characterStats_.load(discRoot_);
      // FUN_00228e28:150, uGpffffadf4. Same layout, different resource.
      DAT_00354d64_objectStats_.load(discRoot_, 0xBD);
      // FUN_00228e28:155, the blob loaded right after it. Nothing warns when it
      // is missing: an attack whose record cannot be read deals the floor of
      // one point, which is what the original's `return 0` leaves it doing.
      DAT_00354d6c_hitParameters_.load(discRoot_);
    }
    sceneScript_.state().FUN_002294d0_load_party_records(characterStats_);
    if (!sceneScript_.state().partyRecordsLoaded)
    {
      std::cout << "[party] SCR.BIN resource 0xBF not readable; followers keep their"
                   " descriptor size\n";
    }

    FUN_00228e28_load_island_areas();
    // FUN_002294D0's last two lines, which FUN_00228E28 runs at boot. 0x513 is
    // the "World Map Display" option, on until the player turns it off.
    sceneScript_.state().FUN_002663a0_setEventFlag(orphen::ported::scene::kIslandMapOptionFlag);
    sceneScript_.state().FUN_002663a0_setEventFlag(0x7BC);

    loadSoundData();
    loadVoiceIndex(config);

    if (mapViewer_.loadedMap() != nullptr)
    {
      // FUN_002000c0:165-167. The boot path names its scene and publishes
      // request 0x2001, and FUN_0022a418 reads those two bits to place the
      // lead: 0x2000 takes the scene's own defaults block, bit 1 stands the
      // player on it. Naming a scene on the command line is that same cold
      // boot, so the request has to stand before the load and be spent after
      // it -- FUN_002239c8 does the clearing for every later load.
      DAT_003551ec_sceneRequest_ = 0x2001;
      if (config.arriveAt.has_value())
      {
        DAT_00325340_requestedSpawn_ = config.arriveAt;
        requestedSpawnFromSceneDefaults_ = false;
        DAT_003551ec_sceneRequest_ = 1;
      }
      else if (config.arriveFloorMask != 0)
      {
        DAT_00355210_arriveFloorMask_ = config.arriveFloorMask;
        DAT_003551ec_sceneRequest_ = 0x10;
      }
      if (config.arrivalPromptSeen)
      {
        if (const auto shown = itemDatabase_.FUN_0022a418_savePromptFlag0e(
                config.discScene.section, config.discScene.entry, false);
            shown != 0)
        {
          sceneScript_.state().FUN_002663a0_setEventFlag(shown);
        }
      }
      // --island-map: the same request, but spent by the scene-change path with
      // the departing scene in the pair it compares against.
      if (config.viaIslandMap && config.hasFromScene && config.discScene.section != kGroupEScene)
      {
        DAT_003551f4_sceneSection_ = static_cast<int>(config.discScene.section);
        DAT_003551f0_sceneEntry_ = static_cast<int>(config.discScene.entry);
        DAT_00354d78_previousSection_ = static_cast<int>(config.fromScene.section);
        DAT_00354d7c_previousEntry_ = static_cast<int>(config.fromScene.entry);
        FUN_002239c8_service_scene_change(0);
      }
      else
      {
        loadSceneForCurrentMap();
        DAT_00354d78_previousSection_ = DAT_003551f4_sceneSection_;
        DAT_00354d7c_previousEntry_ = DAT_003551f0_sceneEntry_;
        if (config.fieldVisit.has_value())
        {
          beginAtBattle(*config.fieldVisit);
        }
      }
      DAT_003551ec_sceneRequest_ = 0;
      if (config.printScriptReport)
      {
        printScriptReport();
      }
      if (config.printSceneTree)
      {
        mapViewer_.printLoadedSceneTree(std::cout);
      }
      if (!config.dumpSceneResourcesPath.empty())
      {
        const std::size_t written = mapViewer_.dumpSceneResources(config.dumpSceneResourcesPath);
        std::cout << "[scene-dump] wrote " << written << " decoded records to "
                  << config.dumpSceneResourcesPath << '\n';
      }
      if (config.printModelReport)
      {
        printModelReport();
      }
      const auto &stats = mapViewer_.loadedMap()->stats;
      std::cout << "[psm2] loaded " << mapViewer_.loadedSourceDescription()
                << " positions=" << stats.positionRecordCount
                << " sectionB=" << stats.sectionBRecordCount
                << " primitives=" << stats.primitiveRecordCount
                << " triangles=" << stats.triangleCount
                << " skipped=" << stats.skippedPrimitiveCount
                << " textures=" << mapViewer_.loadedTexturePageCount() << '\n';
      // The collision broadphase, so a map that silently failed to supply one
      // is visible rather than quietly falling back to the unordered scan.
      std::cout << "[psm2] collision cells=" << stats.occupiedCollisionCells
                << "/" << orphen::ported::psm2::kCollisionGridCells
                << " cellList=" << stats.collisionCellListLength
                << " descriptors=" << mapViewer_.loadedMap()->DAT_003556d8_collisionDescriptors.size()
                << " groups=" << mapViewer_.loadedMap()->DAT_003556e0_collisionGroups.size() << '\n';
      if (orphen::ported::psm2::gGroupProbe)
      {
        std::size_t index = 0;
        for (const auto &group : mapViewer_.loadedMap()->DAT_003556e0_collisionGroups)
        {
          std::cout << "[group] " << index++ << " type=" << group.type
                    << " firstVertex=" << group.firstVertex
                    << " vertexCount=" << group.vertexCount
                    << " rest=" << group.restVertices.size()
                    << " firstPrim=" << group.firstPrimitive
                    << " primCount=" << group.primitiveCount << " pivot=(" << group.pivot.x << ","
                    << group.pivot.y << "," << group.pivot.z << ")";
          // The rest pose's horizontal reach and height range about the pivot,
          // which is what says where a turning group's surfaces are.
          float nearest = 1e9f;
          float farthest = 0.0f;
          float lowest = 1e9f;
          float highest = -1e9f;
          for (const auto &vertex : group.restVertices)
          {
            const float reach = std::sqrt(vertex.x * vertex.x + vertex.y * vertex.y);
            nearest = std::min(nearest, reach);
            farthest = std::max(farthest, reach);
            lowest = std::min(lowest, vertex.z);
            highest = std::max(highest, vertex.z);
          }
          std::cout << " reach=" << nearest << ".." << farthest << " z=" << lowest << ".."
                    << highest << '\n';        }
      }

      // Section G. Worth printing because a map that silently parsed no tracks
      // looks exactly like a map with no animated textures.
      {
        const auto &tracks = mapViewer_.loadedMap()->DAT_003556f4_uvAnimation;
        if (!tracks.empty())
        {
          std::cout << "[psm2] uv animation tracks=" << tracks.size();
          for (std::size_t index = 0; index < tracks.size(); ++index)
          {
            const auto &track = tracks[index];
            std::cout << "  #" << index << ":";
            if (track.frames.size() == 1 && track.frames[0].duration < 0)
            {
              std::cout << "scroll(" << track.frames[0].u << "," << track.frames[0].v << ")";
            }
            else
            {
              std::cout << track.frames.size() << "f";
            }
          }
          std::cout << '\n';
        }
      }

      if (!config.dumpMapTexturesPath.empty())
      {
        mapViewer_.dumpTexturePages(config.dumpMapTexturesPath);
      }

      if (config.probeCentre.has_value())
      {
        printPrimitiveProbe(*config.probeCentre, config.probeRadius);
      }

      const auto &leadState = leadPlayer_.viewState();
      std::cout << "[player] spawn=(" << leadState.position.x << ", " << leadState.position.y
                << ", " << leadState.position.z << ")"
                << " (" << spawnSourceLabel_ << ")"
                << " grounded=" << (leadState.grounded ? 1 : 0) << '\n';
    }

    if (config.debugMovie > 0)
    {
      FUN_00269a98_debug_movie(config.debugMovie);
    }
  }

  // FUN_00269A98, the debug menu's MOVIE No entry. It queues the movie and a
  // scene change to s12_e099 with request 0x2001, and FUN_0022A418 does the
  // rest on the next frame -- so this goes through exactly the path a
  // script's opcode 0x13A does, minus the chain: the destination is section
  // 12, and FUN_002F1808 stops after one film there.
  void PortRuntime::FUN_00269a98_debug_movie(int movieId)
  {
    DAT_003555d2_movieRequest_ = static_cast<std::int8_t>(movieId);
    DAT_003551f4_sceneSection_ = 0xC;
    DAT_003551f0_sceneEntry_ = 99;
    DAT_003551ec_sceneRequest_ = 0x2001;
  }

  void PortRuntime::loadExecutable(const PortRuntimeConfig &config)
  {
    // The entity descriptors the spawn path needs are static tables inside the
    // retail executable, not disc resources. This is optional: without it the
    // port still runs, it just cannot report a spawned object's collision size.
    std::filesystem::path path = config.executablePath;
    if (path.empty() && !config.discRoot.empty())
    {
      const std::filesystem::path candidate = config.discRoot / "SLUS_200.11";
      if (std::filesystem::exists(candidate))
      {
        path = candidate;
      }
    }

    if (path.empty())
    {
      std::cout << "[elf] no executable given; entity descriptors unavailable\n";
      return;
    }

    executable_ = orphen::ported::resource::ElfDataReader::tryOpen(path.string());
    if (!executable_.has_value())
    {
      std::cout << "[elf] could not read " << path.string()
                << "; entity descriptors unavailable\n";
      return;
    }

    descriptorTable_ = orphen::ported::entity::EntityDescriptorTable(&executable_.value());
    actorDispatchTable_ = orphen::ported::entity::ActorDispatchTable(&executable_.value());
    // FUN_002294b8's default loadout at DAT_00318b50 and the item -> effect
    // type table at DAT_00324fc8, both static data in the executable.
    battleParty_.loadStaticTables(executable_.value());
    battleEncounter_.setExecutable(&executable_.value());
    std::cout << "[elf] loaded " << path.string() << " for static tables\n";
  }

  // FUN_002148a8's world. The two callbacks are here rather than in the entity
  // layer because both read state the entity layer has no view of: the loaded
  // models, and the persistent matrix palette bank at DAT_00357E00.
  //
  // The palette is **last frame's**, and that is correct: FUN_0020cdc0's
  // attached branches read the same bank, which the original fills during the
  // draw, so a blade riding a hand is swept from where that hand was when it
  // was last drawn.
  orphen::ported::entity::HitTestEnvironment
  PortRuntime::hitTestEnvironment(std::uint32_t frameTicks)
  {
    orphen::ported::entity::HitTestEnvironment environment;
    environment.entityPool = &entityPool_;
    environment.frameTicks = frameTicks;
    environment.DAT_00354d68_stats = &characterStats_;
    environment.uGpffffadf4_objectStats = &DAT_00354d64_objectStats_;
    environment.DAT_00355208_mapPropBank = DAT_00355208_mapPropBank_;
    environment.DAT_003151c8_hitList = &DAT_003151c8_hitList_;

    environment.modelForSlot = [this](std::size_t slot) -> const orphen::ported::model::Psc3Model *
    {
      if (slot >= orphen::ported::entity::kEntitySlotCount)
      {
        return nullptr;
      }
      const EntityModelBinding *binding =
          modelStore_.bindingForTypeId(entityPool_.slot(slot).effectiveTypeId());
      return binding == nullptr ? nullptr : binding->model;
    };

    environment.FUN_002206a8_spawn_hit_sparks =
        [this](const orphen::ported::entity::OriginalEntity &victim, std::int16_t sourceSide)
    {
      DAT_00355b74_hitSparks_.FUN_002206a8_spawn(victim, sourceSide,
                                                 [this] { return FUN_00216868_random(); });
    };

    environment.FUN_0023f620_count = [this](std::int16_t which, std::int8_t member)
    { battleParty_.FUN_0023f620_count(which, member); };

    if (DAT_003555d3_groupEScene_)
    {
      environment.FUN_00265e28_spawn_burst = [this](float scale, float x, float z, float height)
      {
        // Not actorEnvironment(): that rebuilds the hit test environment this
        // very function lives in. The spawn needs these two and no more.
        orphen::ported::entity::ActorEnvironment spawn;
        spawn.entityPool = &entityPool_;
        spawn.descriptors = &descriptorTable_;
        orphen::ported::entity::FUN_002d6ce0_spawn_burst(scale, scale, 1, x, z, height, spawn);
      };
    }

    // FUN_002d5630, the segmented health bar. The two type 0x68 entities it
    // drives are pool slots 2 and 3, built by loadSceneForCurrentMap.
    environment.FUN_002d5630_damage_bar = [this](bool upperBank, std::int32_t hitPoints,
                                                 std::int32_t maxHitPoints, std::int32_t damage)
    {
      orphen::ported::entity::FUN_002d5630_arm_health_bar(entityPool_, upperBank, hitPoints,
                                                          maxHitPoints, damage,
                                                          DAT_003555d3_groupEScene_);
    };

    environment.FUN_0020cdc0_entity_matrix =
        [this](std::size_t slot) -> std::optional<orphen::ported::model::Matrix4>
    {
      if (slot >= orphen::ported::entity::kEntitySlotCount)
      {
        return std::nullopt;
      }
      const auto &entity = entityPool_.slot(slot);
      const orphen::ported::psm2::Vec3 position{entity.positionX20, entity.positionZ24,
                                                entity.positionY28};
      if (entity.parentSlot192 >= 0)
      {
        const std::size_t parentSlot = static_cast<std::size_t>(entity.parentSlot192);
        if (parentSlot >= DAT_00357e00_bonePalettes_.size() ||
            DAT_00357e00_bonePalettes_[parentSlot].empty())
        {
          return std::nullopt;
        }
        const auto &parent = entityPool_.slot(parentSlot);
        if (entity.attachBone194 < 0)
        {
          return orphen::ported::model::FUN_0020cdc0_attached_root(
              DAT_00357e00_bonePalettes_[parentSlot],
              static_cast<std::size_t>(-static_cast<int>(entity.attachBone194)), position,
              {parent.positionX20, parent.positionZ24,
               parent.positionY28 + parent.height58 * 0.5f},
              entity.facingRadians5c, entity.rotationX154, entity.rotationY158, entity.scale14c,
              entity.scaleZ150);
        }
        return orphen::ported::model::FUN_0020cdc0_rigid_attached_root(
            DAT_00357e00_bonePalettes_[parentSlot],
            static_cast<std::size_t>(entity.attachBone194), position, entity.facingRadians5c,
            entity.rotationX154, entity.rotationY158, entity.scale14c, entity.scaleZ150);
      }
      return orphen::ported::model::FUN_0020cdc0_entity_root(
          {position.x, position.y, orphen::ported::entity::FUN_0020cdc0_drawn_height(entity)},
          entity.facingRadians5c, entity.rotationX154, entity.rotationY158,
          entity.scale14c, entity.scaleZ150);
    };

    return environment;
  }

  orphen::ported::entity::ActorEnvironment PortRuntime::actorEnvironment(std::uint32_t frameTicks)
  {
    orphen::ported::entity::ActorEnvironment environment;
    environment.entityPool = &entityPool_;
    environment.DAT_00354d6c_hitParameters = &DAT_00354d6c_hitParameters_;
    hitTestEnvironment_ = hitTestEnvironment(frameTicks);
    environment.hitTest = &hitTestEnvironment_;
    environment.dispatchTable = &actorDispatchTable_;
    environment.frameTicks = frameTicks;
    // DAT_003556FC, opcode 0xE2's water line. The burning-ship effects stand
    // on it; see ported/entity/original_ship_fire.h.
    environment.DAT_003556fc_effectGroundZ =
        sceneScript_.state().DAT_003556fc_effectGroundZ;
    environment.DAT_003555d0_collisionGroupMoved = DAT_003555d0_collisionGroupMoved_;
    // FUN_002D0EA8's gate: the field HP gauge goes off screen for a game mode
    // other than 0, for letterbox bars, and while a scene change is pending.
    environment.DAT_00354d2c_gameMode = static_cast<int>(DAT_00354d2c_gameMode_);
    environment.DAT_00355054_letterboxMode = DAT_00355054_letterbox_.DAT_00355054_mode();
    environment.DAT_003551ec_sceneRequest = DAT_003551ec_sceneRequest_;
    environment.DAT_00355588_hitEffectRequest = &DAT_00355588_hitEffectRequest_;
    // DAT_003253C0. FUN_0027DC38 walks it every frame and FUN_00276C30 drops a
    // row when a swarm crab leaves the world.
    environment.DAT_003253c0_markers = &battleParty_.markers();
    // The two reads the battle-driven effect behaviours make into the battle
    // tables. Both answer "no battle" outside one, which every caller treats as
    // "the caster is not acting" -- the guard shield closes, the hand effect
    // puts itself away.
    // FUN_0020b600, for FUN_002d73e8. The target cursor is the one behaviour
    // that needs the camera: it projects its target and keeps the answer in
    // +0x20/+0x24 for the screen-space draw branch. `renderCamera_` is the same
    // matrix the sprite pass projects with, so the two agree exactly.
    environment.FUN_0020b600_project =
        [this](const orphen::ported::psm2::Vec3 &world,
               orphen::ported::entity::ActorEnvironment::ProjectedPoint &out) {
          return FUN_0020b600_project(world, out);
        };

    // DAT_00354E96 / DAT_00354ECC, which FUN_002d73e8 reads to decide whether
    // the target display is up and whether the cursors draw at all.
    environment.DAT_00354fc2_battleState = battleParty_.DAT_00354fc2();
    environment.sGpffffb054_countdown = battleEncounter_.sGpffffb054_countdown();
    environment.DAT_00354e96_targetDisplayTicks = battleParty_.DAT_00354e96_displayTimer();
    environment.uGpffffb01c_trapHolding = &uGpffffb01c_trapHolding_;
    environment.DAT_00354ecc_battleSuspended =
        static_cast<std::uint16_t>(battleParty_.DAT_00354ecc());
    // The other side of that word, and DAT_00354EC0 beside it. A level-5 summon
    // raises the first for its whole run and reads the second to decide whether
    // its blast lets the victims move again.
    environment.DAT_00354ecc_setBattleSuspended = [this](std::uint32_t value) {
      battleParty_.setDAT_00354ecc(value);
    };
    environment.DAT_00354ec0_markerTable = battleParty_.DAT_00354ec0_markerTable();
    environment.DAT_00355700_globalFadeCap = &DAT_00355700_globalFadeCap_;
    environment.FUN_00206a90_voice_busy = [this] { return FUN_00206a90_voice_busy(); };
    environment.FUN_00206f08_play_voice = [this](std::uint32_t channel, std::uint32_t clipIndex)
    { return FUN_00206f08_play_voice_clip(channel, clipIndex); };
    environment.DAT_0031da65_voiceChannel = [this](std::int16_t partySlot) {
      return battleParty_.selectedSlot(partySlot);
    };
    environment.DAT_0031da8c_summonExempt =
        [this](std::uint32_t member,
               orphen::ported::entity::ActorEnvironment::SummonExemptSlots &out) {
          using namespace orphen::ported::battle;
          if (member >= kControlBlockCount)
          {
            return false;
          }
          out.DAT_0031da8c_castRing =
              battleParty_.entitySlotAt(kDAT_0031da8c_slotEntity + member * 4u);
          out.DAT_0031daac_shield =
              battleParty_.entitySlotAt(kDAT_0031daac_shieldEntity + member * 4u);
          out.DAT_0031dad0_sharedHitEffect = battleParty_.DAT_0031dad0_sharedHitEffect();
          return true;
        };

    environment.DAT_0031d7b0_battleMember =
        [this](std::uint32_t member,
               orphen::ported::entity::ActorEnvironment::BattleMemberView &out) {
          using namespace orphen::ported::battle;
          if (!battleParty_.battleRunning() || member >= kControlBlockCount)
          {
            return false;
          }
          const auto &tables = battleParty_.tables();
          const std::uint32_t block = BattleTables::controlBlock(member);
          const std::uint32_t record = BattleTables::partyRecord(member);
          out.pendingAction0e = tables.read<std::uint8_t>(block + control::kPendingAction0e);
          out.currentAction0f = tables.read<std::uint8_t>(block + control::kCurrentAction0f);
          out.characterClass = tables.read<std::int16_t>(record);
          out.target = tables.read<std::int16_t>(block + control::kTarget2c);
          // A halfword: FUN_00249270 reads it as a short. A 32-bit read takes
          // the swing timer at +0x3E into the top half.
          out.chargeTimer3c = tables.read<std::int16_t>(record + record::kChargeTimer3c);
          // FUN_00249308: the four attack bytes of the slot this member last
          // fired, at record + 0x18 + slot * 4. selectedSlot is keyed by the
          // 1-based party slot, which is the caster entity's +0x95.
          const std::uint8_t slot =
              battleParty_.selectedSlot(static_cast<std::int16_t>(member + 1u));
          out.spellBlockAddress = record + 0x18u + static_cast<std::uint32_t>(slot) * 4u;
          return true;
        };
    environment.DAT_0031d3c8_battleTableWord = [this](std::uint32_t address) {
      return battleParty_.tables().read<std::uint32_t>(address);
    };
    environment.DAT_0031d3c8_setBattleTableWord = [this](std::uint32_t address,
                                                        std::uint32_t value) {
      battleParty_.tables().write<std::uint32_t>(address, value);
    };
    environment.FUN_002d5630_damage_bar = [this](bool upperBank, std::int32_t hitPoints,
                                                 std::int32_t maxHitPoints, std::int32_t damage)
    {
      orphen::ported::entity::FUN_002d5630_arm_health_bar(entityPool_, upperBank, hitPoints,
                                                          maxHitPoints, damage,
                                                          DAT_003555d3_groupEScene_);
    };

    // The scene script's work array, for the crab. FUN_0027cef8 writes word 1
    // and the wrapper reads word 0; both are the same DAT_00355060 the script's
    // own 0x36 and 0x37 opcodes reach.
    environment.DAT_00355060_scriptWork = [this](std::size_t index) -> std::uint32_t
    {
      const auto &work = sceneScript_.state().DAT_00355060_work;
      return index < orphen::ported::script::SceneScriptState::kWorkWordCount ? work[index] : 0u;
    };
    environment.DAT_00355060_setScriptWork = [this](std::size_t index, std::uint32_t value)
    {
      auto &work = sceneScript_.state().DAT_00355060_work;
      if (index < orphen::ported::script::SceneScriptState::kWorkWordCount)
      {
        work[index] = value;
      }
    };

    environment.FUN_00248f18_find_by_tag = [this](std::int16_t tag) -> std::int32_t
    {
      return orphen::ported::battle::BattleEncounter::FUN_00248f18_find_by_tag(entityPool_, tag);
    };

    environment.FUN_0022dbc8_show_map_primitives = [this](std::uint32_t groupMask, bool visible)
    {
      auto *map = mapViewer_.loadedMap();
      if (map == nullptr)
      {
        return;
      }
      const std::size_t count =
          std::min(map->DAT_003556ac_dRecords80.size(), map->DAT_003556b0_dRecords78.size());
      for (std::size_t index = 0; index < count; ++index)
      {
        if ((map->DAT_003556b0_dRecords78[index].terrainFlags & groupMask) == 0)
        {
          continue;
        }
        auto &flags = map->DAT_003556ac_dRecords80[index].primitiveFlags;
        flags = visible ? (flags & ~orphen::ported::render::visibility::kHiddenBit)
                        : (flags | orphen::ported::render::visibility::kHiddenBit);
      }
    };

    environment.FUN_0022dc68_enable_map_terrain = [this](std::uint32_t groupMask, bool solid)
    { FUN_0022dc68_enable_map_terrain(groupMask, solid); };

    environment.FUN_0022dcf0_shake_camera = [this](float magnitude, std::int16_t durationTicks)
    { DAT_00355664_cameraShake_.FUN_0022dcf0_request(magnitude, durationTicks); };

    // FUN_0021ED50 into the DAT_00355B60 pool, the same one script opcode 0x10F
    // fills. The s14_e002 boss is the only actor that spawns into it.
    environment.FUN_0021ed50_spawn_fountain =
        [this](float rise, float fall, float drift, float speedRange, float zJitterRange,
               float size, float x, float y, float z, int count, std::int16_t lifeUnit,
               std::uint8_t loop, std::int8_t cameraRelative, std::uint32_t colour)
    {
      DAT_00355b60_fountain_.FUN_0021ed50_spawn(rise, fall, drift, speedRange, zJitterRange, size,
                                                x, y, z, count, lifeUnit, loop, cameraRelative,
                                                colour, [this]() { return FUN_00216868_random(); });
    };

    // The enemy side. `record` is the entity's +0x198 as the port spells it:
    // the actor record's offset in the encounter blob, or -1 for the scratch
    // FUN_0023f8b8 hands back when no group names the entity's id.
    //
    // DAT_0031D178 is a real global in the original and it overlaps its
    // neighbours -- FUN_0023f8b8 writes 0xFF into what an unbound enemy then
    // reads as its pending action, and the byte after that is the unbound tally
    // DAT_0031D17B. The port keeps the 0xFF (it is what drives the unbound
    // enemy down the original's "unknown action" branch) and keeps the tally
    // separate, in BattleTrace.
    environment.sGpffffb052_battleFlags = battleParty_.sGpffffb052();
    environment.DAT_003551f8_sceneEntry = DAT_003551f8_groupEntry_;
    environment.FUN_00249610_battle_update = [this, frameTicks](std::size_t slot) {
      orphen::ported::battle::FUN_00249610_battle_character_update(
          battleUpdateEnvironment(static_cast<std::uint16_t>(frameTicks)), slot);
    };
    environment.uGpffffadf8_stats = &characterStats_;
    environment.DAT_00354eb4_battleActor =
        [this](std::int32_t record,
               orphen::ported::entity::ActorEnvironment::BattleActorView &out) {
          using namespace orphen::ported::battle;
          using View = orphen::ported::entity::ActorEnvironment;
          if (record == View::kDAT_0031d178_scratchRecord)
          {
            out = DAT_0031d178_unboundActor_;
            return true;
          }
          if (record < 0)
          {
            return false; // the original's null +0x198
          }
          if (!battleEncounter_.available())
          {
            return false;
          }
          const auto at = static_cast<std::uint32_t>(record);
          out.pendingAction0e = battleEncounter_.read<std::uint8_t>(at + actor::kPendingAction0e);
          out.currentAction0f = battleEncounter_.read<std::uint8_t>(at + actor::kCurrentAction0f);
          out.target2c = battleEncounter_.read<std::int16_t>(at + actor::kTarget2c);
          out.flags38 = battleEncounter_.read<std::uint32_t>(at + actor::kFlags38);
          out.spawnX14 = battleEncounter_.read<std::int16_t>(at + actor::kSpawnX14);
          out.spawnZ16 = battleEncounter_.read<std::int16_t>(at + actor::kSpawnY16);
          out.spawnY18 = battleEncounter_.read<std::int16_t>(at + actor::kSpawnZ18);
          out.attackRange1a = battleEncounter_.read<std::int16_t>(at + 0x1A);
          return true;
        };
    environment.DAT_00354eb4_setBattleActor =
        [this](std::int32_t record,
               const orphen::ported::entity::ActorEnvironment::BattleActorView &in) {
          using namespace orphen::ported::battle;
          using View = orphen::ported::entity::ActorEnvironment;
          if (record == View::kDAT_0031d178_scratchRecord)
          {
            DAT_0031d178_unboundActor_ = in;
            return;
          }
          if (record < 0)
          {
            return;
          }
          if (!battleEncounter_.available())
          {
            return;
          }
          const auto at = static_cast<std::uint32_t>(record);
          battleEncounter_.write<std::uint8_t>(at + actor::kPendingAction0e, in.pendingAction0e);
          battleEncounter_.write<std::uint8_t>(at + actor::kCurrentAction0f, in.currentAction0f);
          battleEncounter_.write<std::int16_t>(at + actor::kTarget2c, in.target2c);
          battleEncounter_.write<std::uint32_t>(at + actor::kFlags38, in.flags38);
          battleEncounter_.write<std::int16_t>(at + 0x1A, in.attackRange1a);
        };
    environment.FUN_0023f8b8_bind_battle_actor = [this](std::size_t entitySlot) -> std::int32_t
    {
      const std::uint32_t bound = battleEncounter_.FUN_0023f8b8_bind_entity(
          entityPool_, entitySlot, &DAT_00354d6c_hitParameters_);
      if (bound == 0)
      {
        battleTrace_.recordUnboundBattleActor(entityPool_.slot(entitySlot).byte95);
        DAT_0031d178_unboundActor_ = {};
        DAT_0031d178_unboundActor_.pendingAction0e = 0xFF;
        return orphen::ported::entity::ActorEnvironment::kDAT_0031d178_scratchRecord;
      }
      return static_cast<std::int32_t>(bound);
    };
    environment.FUN_0023eff8_enemy_count = [this]() -> std::int32_t
    { return battleEncounter_.FUN_0023eff8_enemy_count(entityPool_); };
    environment.FUN_0023ece8_threat = [this](std::size_t slot) -> std::uint32_t
    {
      using namespace orphen::ported::battle;
      const auto &tables = battleParty_.tables();
      std::uint32_t threat = 0;
      const std::int32_t members = battleParty_.DAT_00354ebc_memberCount();
      for (std::int32_t member = 0; member < members; ++member)
      {
        const auto memberU = static_cast<std::uint32_t>(member);
        const std::uint32_t control = BattleTables::controlBlock(memberU);
        if (battleParty_.entitySlotAt(control + control::kEntity08) == kNoEntity)
        {
          continue;
        }
        // The original compares the low byte of the slot against the target.
        if (static_cast<std::uint32_t>(battleParty_.FUN_002493b8_target(memberU)) !=
            (static_cast<std::uint32_t>(slot) & 0xFFu))
        {
          continue;
        }
        const auto pending = tables.read<std::uint8_t>(control + control::kPendingAction0e);
        const auto current = tables.read<std::uint8_t>(control + control::kCurrentAction0f);
        if (current == 0x84)
        {
          threat = std::max<std::uint32_t>(threat, 1);
        }
        else if (current == 0x8B)
        {
          threat = std::max<std::uint32_t>(threat, 2);
        }
        if (pending == 0x8D || current == 0x8D)
        {
          threat = std::max<std::uint32_t>(threat, 3);
        }
      }
      return threat;
    };
    environment.FUN_0023ecb8_guard_chance = [this](std::uint8_t id) -> std::int32_t
    {
      const std::uint32_t record = battleEncounter_.FUN_0023eba0_find(id, false);
      return record == 0 ? 0 : battleEncounter_.read<std::uint8_t>(record + 0x25);
    };
    environment.FUN_0023ec80_guard_ticks = [this](std::uint8_t id) -> std::int32_t
    {
      const std::uint32_t record = battleEncounter_.FUN_0023eba0_find(id, false);
      return record == 0 ? 0 : static_cast<std::int32_t>(battleEncounter_.read<std::uint8_t>(record + 0x24)) << 2;
    };
    environment.FUN_002475b8_find_path = [this](std::int16_t type, std::int8_t id, std::int8_t key,
                                                 std::int8_t nth, std::int8_t field)
    { return battleEncounter_.FUN_002475b8_find(type, id, key, nth, field); };
    environment.pathLapTicks = [this](std::uint32_t record)
    { return battleEncounter_.pathLapTicks(record); };
    environment.DAT_00354fb4_path_of = [this](std::uint8_t id)
    { return battleEncounter_.DAT_00354fb4_path_of(id); };
    environment.actorPathByte = [this](std::uint32_t record, std::uint32_t offset)
    { return battleEncounter_.read<std::uint8_t>(record + offset); };
    environment.setActorPathByte = [this](std::uint32_t record, std::uint32_t offset,
                                          std::uint8_t value)
    { battleEncounter_.write<std::uint8_t>(record + offset, value); };
    environment.FUN_0023eba0_find_record = [this](std::uint8_t id, bool allowUnbound)
    { return battleEncounter_.FUN_0023eba0_find(id, allowUnbound); };
    environment.iGpffffb5c8_lure = &iGpffffb5c8_lure_;
    environment.DAT_00573a30_swarmDust = &DAT_00573a30_swarmDust_;
    environment.DAT_00355d94_swarmWake = &DAT_00355d94_swarmWake_;
    environment.DAT_00355de0_quarisAura = &DAT_00355de0_quarisAura_;
    environment.FUN_00266ce8_sample_path = [this](std::uint32_t record, float t)
    { return battleEncounter_.FUN_00266ce8_sample_path(record, t); };
    environment.FUN_002d8948_attach_cursor = [this](std::size_t slot)
    { battleParty_.FUN_002d8948_attach_cursor(battleEnvironment(), battleEncounter_, slot); };
    environment.FUN_002f0bc8_party_to_heal = [this]()
    {
      std::vector<std::size_t> members;
      battleParty_.FUN_0023f620_count(6, 1);
      for (std::int16_t member = 0; member < battleParty_.DAT_00354ebc_memberCount(); ++member)
      {
        const auto index = static_cast<std::uint32_t>(member);
        const std::int32_t slot = battleParty_.entitySlotAt(
            orphen::ported::battle::BattleTables::controlBlock(index) + orphen::ported::battle::control::kEntity08);
        if (slot < 0 || static_cast<std::int16_t>(
                            entityPool_.slot(static_cast<std::size_t>(slot)).staggerTimer12a) < 1)
        {
          continue;
        }
        const std::int32_t auraSlot =
            battleParty_.entitySlotAt(orphen::ported::battle::kDAT_0031da7c_auraEntity + index * 4u);
        if (auraSlot >= 0)
        {
          auto &aura = entityPool_.slot(static_cast<std::size_t>(auraSlot));
          if (static_cast<std::int16_t>(aura.fadeRamp62) > 0)
          {
            aura.fadeRamp62 = 1;
          }
        }
        members.push_back(static_cast<std::size_t>(slot));
      }
      return members;
    };
    environment.FUN_0023ee20_set_untargetable = [this](std::uint8_t id, bool untargetable)
    {
      // FUN_0023EE20 / FUN_0023EE88: record +0x38 bit 0x40, and the +0x0D
      // cursor dimmed (FUN_002D73C0) -- or shown and undimmed.
      const std::uint32_t record = battleEncounter_.FUN_0023eba0_find(id, false);
      if (record == 0)
      {
        return;
      }
      const auto flags = battleEncounter_.read<std::uint32_t>(record + 0x38);
      battleEncounter_.write<std::uint32_t>(record + 0x38, untargetable ? (flags | 0x40u) : (flags & ~0x40u));
      const auto cursor = battleEncounter_.read<std::uint8_t>(record + 0x0D);
      if (cursor == 0 || cursor >= entityPool_.slotCount())
      {
        return;
      }
      auto &marker = entityPool_.slot(cursor);
      if (untargetable)
      {
        marker.cursorFlags198 = static_cast<std::uint8_t>(marker.cursorFlags198 | 0x20u);
      }
      else
      {
        marker.halfword08 = static_cast<std::uint16_t>(marker.halfword08 & 0xFFFEu);
        marker.cursorFlags198 = static_cast<std::uint8_t>(marker.cursorFlags198 & 0xDFu);
      }
    };
    environment.DAT_0058b970_elementDamage = &DAT_0058b970_elementDamage_;
    // FUN_002f1380: place, size and un-hide the one shared hit effect. The
    // entity it moves is the battle module's DAT_0031DAD0; the word it raises
    // is the runtime's DAT_00355588. FUN_002deae8 calls it every frame Bite of
    // Lightning is charging, which is what makes the blue circle on the ground
    // grow with the charge.
    environment.FUN_002f1380_show_hit_effect =
        [this](float scale, float height, const orphen::ported::psm2::Vec3 &position) {
          const std::int32_t slot = battleParty_.DAT_0031dad0_sharedHitEffect();
          if (slot < 0 || static_cast<std::size_t>(slot) >= orphen::ported::entity::kEntitySlotCount)
          {
            return;
          }
          auto &effect = entityPool_.slot(static_cast<std::size_t>(slot));
          effect.positionX20 = position.x;
          effect.positionZ24 = position.y;
          effect.positionY28 = position.z;
          effect.groundHeight4c = position.z;
          effect.previousGroundHeight50 = position.z;
          effect.scale14c = scale;
          effect.scaleZ150 = height;
          DAT_00355588_hitEffectRequest_ =
              static_cast<std::uint16_t>(DAT_00355588_hitEffectRequest_ | 1u);
        };
    // FUN_002493f0: where this caster's elemental spell lands, and its target.
    environment.FUN_002493f0_spell_landing =
        [this](std::size_t casterSlot, orphen::ported::psm2::Vec3 &out) -> std::int32_t {
      if (!battleParty_.battleRunning() ||
          casterSlot >= orphen::ported::entity::kEntitySlotCount)
      {
        return -1;
      }
      return orphen::ported::battle::FUN_002493f0_spell_landing(
          battleParty_, entityPool_.slot(casterSlot), out);
    };
    environment.pushOutCounter = &pushOutCount_;
    environment.frameNumber = frameCount_;
    environment.boneOverrides = DAT_004a7e00_boneOverrides_;
    // FUN_00266368 reads the flag bank that lives in the script state, so the
    // actor tick borrows it rather than owning a second copy.
    environment.eventFlag = [this](std::uint32_t flagId)
    { return sceneScript_.state().FUN_00266368_eventFlag(flagId); };
    environment.FUN_002663a0_setEventFlag = [this](std::uint32_t flagId)
    { sceneScript_.state().FUN_002663a0_setEventFlag(flagId); };
    environment.set_DAT_00343692_partySlot = [this](std::size_t index, std::uint16_t poolSlot)
    { sceneScript_.state().DAT_00343692_partySlots[index] = poolSlot; };
    environment.descriptors = &descriptorTable_;
    environment.camera = &fieldCamera_;
    // FUN_00201a38's smear. The boss camera director writes DAT_00355661 and
    // DAT_00343880 directly, the way FUN_00277d30 does.
    environment.DAT_00343878_frameFeedback = &DAT_00343878_frameFeedback_;
    environment.DAT_00355a9c_dust = &DAT_00355a9c_dust_;
    environment.DAT_00343691_strength = sceneScript_.state().DAT_00343688_partyRecords[0].byte09;
    environment.DAT_00355b6c_plumes = &DAT_00355b6c_plumes_;
    environment.DAT_00355b58_spray = &DAT_00355b58_spray_;
    environment.DAT_00355628_drawDistance = mapViewer_.drawDistance();
    environment.DAT_00355678_fogColour = sceneScript_.state().uGpffffb708_color2;
    environment.set_DAT_00355678_fogColour = [this](std::uint32_t colour)
    { sceneScript_.state().uGpffffb708_color2 = colour; };
    environment.set_DAT_0035521d_mayWalkHome = [this](bool may) { DAT_0035521d_mayWalkHome_ = may; };
    environment.DAT_0025d0e0_screenFade = &DAT_00571dc0_screenFade_;
    environment.set_DAT_003556fc_effectGroundZ = [this](float value)
    { sceneScript_.state().DAT_003556fc_effectGroundZ = value; };
    environment.FUN_00260738_move_collision_group =
        [this](std::uint32_t group, std::uint8_t channel, float value, bool rotation)
    {
      auto *map = mapViewer_.loadedMap();
      if (map == nullptr)
      {
        return;
      }
      if (rotation)
      {
        orphen::ported::psm2::FUN_00260738_set_group_rotation(*map, group, channel, value);
        return;
      }
      orphen::ported::psm2::FUN_00260738_set_group_translation(*map, group, channel, value);
    };
    environment.DAT_0035567c_fogNear = mapViewer_.fogNear();
    environment.DAT_00355680_fogFar = mapViewer_.fogFar();
    environment.set_DAT_0035567c_fogBand = [this](float nearDistance, float farDistance)
    { mapViewer_.setFogBand(nearDistance, farDistance); };
    environment.DAT_0031d7b0_readPlayerControl =
        [this](std::uint32_t offset, std::uint32_t width) -> std::uint32_t
    {
      const std::uint32_t address =
          orphen::ported::battle::BattleTables::controlBlock(
              static_cast<std::uint32_t>(battleParty_.DAT_00354ebe_playerSlot() - 1)) +
          offset;
      auto &tables = battleParty_.tables();
      if (width == 1)
      {
        return tables.read<std::uint8_t>(address);
      }
      if (width == 2)
      {
        return tables.read<std::uint16_t>(address);
      }
      return tables.read<std::uint32_t>(address);
    };
    environment.DAT_0031d7b0_writePlayerControl =
        [this](std::uint32_t offset, std::uint32_t width, std::uint32_t value)
    {
      const std::uint32_t address =
          orphen::ported::battle::BattleTables::controlBlock(
              static_cast<std::uint32_t>(battleParty_.DAT_00354ebe_playerSlot() - 1)) +
          offset;
      auto &tables = battleParty_.tables();
      if (width == 1)
      {
        tables.write<std::uint8_t>(address, static_cast<std::uint8_t>(value));
        return;
      }
      if (width == 2)
      {
        tables.write<std::uint16_t>(address, static_cast<std::uint16_t>(value));
        return;
      }
      tables.write<std::uint32_t>(address, value);
    };
    environment.DAT_003555b4_frameCounter = DAT_003555b4_frameCounter_;
    environment.cGpffffb6d0_deathLatch = cGpffffb6d0_deathLatch_;
    environment.DAT_003555e8_stickMagnitude = DAT_003555e8_stickMagnitude_;
    environment.DAT_00343692_partySlots = sceneScript_.state().DAT_00343692_partySlots;
    environment.DAT_00355704_leadTrail = DAT_00355704_leadTrail_;
    environment.DAT_00355708_leadTrailCursor = DAT_00355708_leadTrailCursor_;

    // FUN_0023ae60: the point's bearing from pool slot 1 against the camera's
    // yaw (uGpffffb6d4), inside the cone at DAT_00352600/604 -- +/- 40 degrees.
    environment.FUN_0023ae60_on_camera_axis = [this](float x, float z) {
      // 0x00352600 / 0x00352604: -pi/4 and +pi/4. The port had +-0.6981316
      // (40 degrees) here, which is a narrower cone, so a follower counted as
      // off camera sooner and took state 6's teleport more readily than the
      // original allows.
      constexpr float kfGpffff8690_coneLow = -0.785398006f;
      constexpr float kfGpffff8694_coneHigh = 0.785398006f;
      const auto &reference = entityPool_.slot(1);
      const float bearing = std::atan2(z - reference.positionZ24, x - reference.positionX20);
      const float delta =
          orphen::ported::model::FUN_002166e8_angle_delta(fieldCamera_.yawRadians(), bearing);
      return delta > kfGpffff8690_coneLow && delta < kfGpffff8694_coneHigh;
    };

    // FUN_00227798 and the graph it feeds. The probe is the single-point form
    // of the ground query -- entity flags 2, no body band, no reject mask --
    // and it hands back DAT_00354d4e as well as the height, because the graph
    // is built out of *which primitive answered*, not out of how high it was.
    environment.iGpffffb0e8_sceneScript = sceneScript_.blob();
    environment.FUN_00225c90_advance_slot = [this, frameTicks](std::size_t slot)
    {
      if (slot >= orphen::ported::entity::kEntitySlotCount)
      {
        return;
      }
      auto &entity = entityPool_.slot(slot);
      const EntityModelBinding *binding = modelStore_.bindingForTypeId(entity.effectiveTypeId());
      if (binding == nullptr || binding->model == nullptr)
      {
        return;
      }
      orphen::ported::model::FUN_00225c90_advance_animation(entity, *binding->model, frameTicks);
    };
    environment.followerNavmesh = &followerNavmesh_;
    environment.psm2Map = mapViewer_.loadedMap();
    environment.DAT_003556e0_collisionGroup =
        [this](std::size_t group) -> orphen::ported::psm2::CollisionGroup *
    {
      auto *map = mapViewer_.loadedMap();
      return map != nullptr && group < map->DAT_003556e0_collisionGroups.size()
                 ? &map->DAT_003556e0_collisionGroups[group]
                 : nullptr;
    };
    environment.DAT_00355020_climbGraph = &DAT_00355020_climbGraph_;
    environment.DAT_00355030_skipCornerCut = &DAT_00355030_skipCornerCut_;
    if (const auto *loadedMap = mapViewer_.loadedMap(); loadedMap != nullptr)
    {
      environment.FUN_00227798_probe =
          [loadedMap](float x, float y, float z) -> orphen::ported::entity::NavGroundProbe
      {
        const auto sample = FUN_00227070_sample_ground(*loadedMap, x, y, z, 0.0f, 0.0f, 2u, 0u);
        orphen::ported::entity::NavGroundProbe probe;
        probe.height = sample.height;
        probe.DAT_00354d4e_packedPrimitive =
            static_cast<std::int16_t>(sample.found ? sample.packedPrimitive : -1);
        return probe;
      };
    }

    environment.mapPrimitive = [this](std::int32_t packedPrimitive)
        -> std::optional<orphen::ported::entity::ActorEnvironment::MapPrimitive>
    {
      const auto *loadedMap = mapViewer_.loadedMap();
      if (loadedMap == nullptr || packedPrimitive < 0)
      {
        return std::nullopt;
      }
      const std::size_t index = static_cast<std::size_t>(packedPrimitive) & 0x3FFFu;
      if (index >= loadedMap->DAT_003556ac_dRecords80.size() ||
          index >= loadedMap->DAT_003556b0_dRecords78.size())
      {
        return std::nullopt;
      }
      orphen::ported::entity::ActorEnvironment::MapPrimitive primitive;
      primitive.centerX = loadedMap->DAT_003556ac_dRecords80[index].center.x;
      primitive.centerZ = loadedMap->DAT_003556ac_dRecords80[index].center.y;
      primitive.centerY = loadedMap->DAT_003556ac_dRecords80[index].center.z;
      primitive.terrainFlags = loadedMap->DAT_003556b0_dRecords78[index].terrainFlags;
      return primitive;
    };

    // FUN_0020da68: the entity layer has no model store, so the sampler comes
    // in the same way the role lookup above does. `firstPoseColumnForAnimation`
    // is FUN_0020da68's own `*(short *)(param_4 * 4 + animationTable[anim])`
    // with param_4 == 0 -- the animation's first key column.
    environment.FUN_0020da68_sample_bone_pose =
        [this](std::size_t slot, std::size_t bone, std::uint16_t animation)
        -> std::optional<std::array<float, orphen::ported::model::kPoseFieldCount>>
    {
      if (slot >= entityPool_.slotCount())
      {
        return std::nullopt;
      }
      const EntityModelBinding *binding =
          modelStore_.bindingForTypeId(entityPool_.slot(slot).effectiveTypeId());
      if (binding == nullptr || binding->model == nullptr)
      {
        return std::nullopt;
      }
      const auto &model = *binding->model;
      const std::uint16_t column =
          orphen::ported::model::firstPoseColumnForAnimation(model, model.blob, animation);
      const orphen::ported::model::BonePose pose =
          orphen::ported::model::FUN_0020d378_sample_bone(model, model.blob, bone, column);
      // FUN_0020d8c0's field order: rotation xyz, translation xyz, scale.
      return std::array<float, orphen::ported::model::kPoseFieldCount>{
          pose.rotationRadians.x, pose.rotationRadians.y, pose.rotationRadians.z,
          pose.translation.x,     pose.translation.y,     pose.translation.z,
          pose.scale};
    };

    environment.FUN_0020d9d8_bone_yaw = [this](std::size_t slot, std::size_t bone) -> float
    {
      if (slot >= DAT_003ffe00_poseFilters_.size())
      {
        return 0.0f;
      }
      return orphen::ported::model::FUN_0020d9d8_read_bone_pose(DAT_003ffe00_poseFilters_[slot],
                                                                bone)[2];
    };

    // DAT_00343888. The blade of type 0x42 owns a slot for as long as it
    // lives, so the actor loop needs write access to the same table the script
    // opcodes and the renderer read.
    environment.DAT_00343888_lights = &sceneScript_.state().DAT_00343888_lights;

    // FUN_0020dc88(entity, 0, DAT_003266f8, out): 0.65 up the entity's own bone
    // 0, in world space. The palette is last frame's -- the pose pass runs
    // after the actor loop, exactly as FUN_0020c810 does after FUN_00239ce0 --
    // and on the first frame there is none at all, which is the case the
    // original answers by walking +0x192 to the root and using its position.
    environment.FUN_0020dc88_bone_point =
        [this](std::size_t slot, std::size_t bone,
               const orphen::ported::psm2::Vec3 &localOffset) -> orphen::ported::psm2::Vec3
    {
      if (slot >= entityPool_.slotCount())
      {
        return {};
      }
      std::size_t root = slot;
      while (entityPool_.slot(root).parentSlot192 >= 0)
      {
        root = static_cast<std::size_t>(entityPool_.slot(root).parentSlot192);
      }
      const auto &rootEntity = entityPool_.slot(root);
      const orphen::ported::psm2::Vec3 fallback{
          rootEntity.positionX20, rootEntity.positionZ24,
          rootEntity.positionY28 + rootEntity.height58 * 0.5f};
      // +0x0C bit 0x2000: posed by the last draw walk. A hidden or culled entity
      // has a palette from some earlier frame, and the original will not use it.
      if (slot >= DAT_00357e00_bonePalettes_.size() ||
          (entityPool_.slot(slot).collisionFlags0c & 0x2000u) == 0)
      {
        return fallback;
      }
      return orphen::ported::model::FUN_0020dc88_bone_point(DAT_00357e00_bonePalettes_[slot], bone,
                                                            localOffset, fallback);
    };

    // The same lookup the script environment gets. FUN_002d2f40 hangs its rig
    // together by role, so type 0x28 needs it inside the actor loop.
    environment.FUN_0020dd78_bone_for_role = [this](std::size_t slot, std::uint8_t role) -> std::size_t
    {
      if (slot >= entityPool_.slotCount())
      {
        return 0;
      }
      const EntityModelBinding *binding =
          modelStore_.bindingForTypeId(entityPool_.slot(slot).effectiveTypeId());
      if (binding == nullptr || binding->model == nullptr)
      {
        return 0;
      }
      return orphen::ported::model::FUN_0020dd78_bone_for_role(*binding->model, role);
    };

    // FUN_0025bf20, type 0x38. Re-entering the interpreter from inside the actor
    // loop is safe because the scene tick has already finished by then --
    // FUN_00239ce0 runs between FUN_0025b778 and FUN_0025b918, exactly as here.
    environment.FUN_0025bf20_run_npc_body =
        [this, frameTicks](std::size_t slot, std::int16_t bodyOffset)
    {
      sceneScript_.FUN_0025bf20_run_npc_body(bodyOffset, scriptEnvironment(frameTicks),
                                             scriptTrace_, slot);
    };
    // FUN_002d2470's detonation burst. The pool is the runtime's, so the
    // behaviour reaches it the same way it reaches the light table.
    environment.FUN_002d2470_spawn_impact_burst =
        [this](const orphen::ported::entity::OriginalEntity &source, std::size_t slot)
    {
      DAT_00355620_particles_.FUN_002d2470_spawn_impact_burst(
          source, slot, [this] { return FUN_00216868_random(); });
    };
    environment.FUN_00267d38_playSound =
        [this](std::uint16_t cue, const orphen::ported::entity::OriginalEntity &at)
    { soundEngine_.FUN_00267d38_play_at(cue, at.positionX20, at.positionZ24, at.positionY28); };
    // FUN_00267d88: the same play with the volume left to the caller. The
    // sound engine has always had FUN_00267A80's negative-volume branch; until
    // now nothing in the actor layer could reach it, so every boss cue that
    // asks for -1 was attenuated as though it had asked for 100.
    environment.FUN_00267d88_playSoundScaled =
        [this](std::uint16_t cue, const orphen::ported::entity::OriginalEntity &at, int volume)
    {
      soundEngine_.FUN_00267a80_play_at(cue, at.positionX20, at.positionZ24, at.positionY28,
                                        volume);
    };
    environment.FUN_002057c8_keyOn = [this](std::uint16_t cue, int volumeLeft, int volumeRight)
    { soundEngine_.FUN_002057c8_key_on(cue, volumeLeft, volumeRight); };
    environment.FUN_00205d90_play_music_slot = [this](std::size_t slot, int fader)
    { soundEngine_.FUN_00205d90_play_slot(slot, fader); };
    environment.FUN_00205f40_stop_music_slot = [this](std::size_t slot)
    { soundEngine_.FUN_00205f40_stop_slot(slot); };
    environment.FUN_00206260_ramp_down_music_slot =
        [this](std::size_t slot, int speed, int targetFader)
    { soundEngine_.FUN_00206260_ramp_down_slot(slot, speed, targetFader); };

    // FUN_00216868, the original's own generator -- see original_random.h.
    environment.random = [this]() -> std::uint32_t { return FUN_00216868_random(); };
    // FUN_0030c130, the C library's rand().
    environment.FUN_0030c130_rand = [this]() -> std::uint32_t
    {
      DAT_0034ad88_randNext_ = DAT_0034ad88_randNext_ * 0x41C64E6Du + 0x3039u;
      return DAT_0034ad88_randNext_ & 0x7FFFFFFFu;
    };

    if (const auto *loadedMap = mapViewer_.loadedMap(); loadedMap != nullptr)
    {
      environment.terrainSurface =
          [loadedMap](float x, float y, float feetHeight, float bodyHeight, float radius,
                      std::uint16_t entityFlags04, std::uint32_t rejectTerrainMask)
          -> std::optional<orphen::ported::entity::ActorEnvironment::TerrainSurface>
      {
        const auto sample = FUN_00227070_sample_ground(*loadedMap, x, y, feetHeight, bodyHeight,
                                                       radius, entityFlags04, rejectTerrainMask);
        if (!sample.found)
        {
          return std::nullopt;
        }

        orphen::ported::entity::ActorEnvironment::TerrainSurface surface;
        surface.height = sample.height;
        surface.lowestCornerHeight = sample.lowestCornerHeight;
        surface.terrainFlags = sample.terrainFlagsWinning;
        surface.terrainFlagsAll = sample.terrainFlagsAll;
        surface.primitiveIndex = sample.packedPrimitive;
        surface.cornerHeights = sample.cornerHeights;
        surface.cornerPrimitives = sample.cornerPrimitives;
        surface.sampledFourCorners = sample.sampledFourCorners;
        surface.slopeAngle = sample.slopeAngle;
        return surface;
      };

      environment.terrainSurfaceMasked =
          [loadedMap](float x, float y, float feetHeight, float bodyHeight, float radius,
                      std::uint16_t entityFlags04, std::uint32_t rejectTerrainMask,
                      std::uint8_t embeddedMask)
          -> std::optional<orphen::ported::entity::ActorEnvironment::TerrainSurface>
      {
        const auto sample = FUN_00227070_sample_ground(*loadedMap, x, y, feetHeight, bodyHeight,
                                                       radius, entityFlags04, rejectTerrainMask,
                                                       embeddedMask);
        if (!sample.found)
        {
          return std::nullopt;
        }

        orphen::ported::entity::ActorEnvironment::TerrainSurface surface;
        surface.height = sample.height;
        surface.lowestCornerHeight = sample.lowestCornerHeight;
        surface.terrainFlags = sample.terrainFlagsWinning;
        surface.terrainFlagsAll = sample.terrainFlagsAll;
        surface.primitiveIndex = sample.packedPrimitive;
        surface.cornerHeights = sample.cornerHeights;
        surface.cornerPrimitives = sample.cornerPrimitives;
        surface.sampledFourCorners = sample.sampledFourCorners;
        surface.slopeAngle = sample.slopeAngle;
        return surface;
      };

      // The same scan without the `found` gate. See the declaration.
      environment.FUN_00227390_corner_sample =
          [loadedMap](float x, float y, float feetHeight, float bodyHeight, float radius,
                      std::uint16_t entityFlags04, std::uint32_t rejectTerrainMask)
          -> std::optional<orphen::ported::entity::ActorEnvironment::TerrainSurface>
      {
        const auto sample = FUN_00227070_sample_ground(*loadedMap, x, y, feetHeight, bodyHeight,
                                                       radius, entityFlags04, rejectTerrainMask);
        orphen::ported::entity::ActorEnvironment::TerrainSurface surface;
        surface.height = sample.height;
        surface.lowestCornerHeight = sample.lowestCornerHeight;
        surface.terrainFlags = sample.terrainFlagsWinning;
        surface.terrainFlagsAll = sample.terrainFlagsAll;
        surface.primitiveIndex = sample.packedPrimitive;
        surface.cornerHeights = sample.cornerHeights;
        surface.cornerPrimitives = sample.cornerPrimitives;
        surface.sampledFourCorners = sample.sampledFourCorners;
        surface.slopeAngle = sample.slopeAngle;
        return surface;
      };
    }

    environment.bandanaState = &DAT_0054ee00_bandana_;
    environment.bandanaEnvironment =
        [this](std::size_t slot) -> orphen::ported::entity::BandanaEnvironment
    {
      orphen::ported::entity::BandanaEnvironment bandana;
      bandana.selfPalette = DAT_00357e00_bonePalettes_[slot];
      bandana.frameCounter003555b4 = DAT_003555b4_frameCounter_;
      bandana.tickCounter003555b8 = DAT_003555b8_tickCounter_;
      bandana.random = [this]() -> std::uint32_t { return FUN_00216868_random(); };

      // FUN_00213720's walk up +0x192 to the root of the attachment chain. The
      // bandana hangs directly off the lead player, so one hop; the loop is
      // here because the original has it and a second attachment would need it.
      const auto &self = entityPool_.slot(slot);
      std::size_t root = slot;
      while (entityPool_.slot(root).parentSlot192 >= 0)
      {
        root = static_cast<std::size_t>(entityPool_.slot(root).parentSlot192);
      }
      const auto &rootEntity = entityPool_.slot(root);
      bandana.rootFacingRadians = rootEntity.facingRadians5c;
      bandana.rootFadeLevel = rootEntity.fadeLevel134;
      // FUN_0020dc88's fallback, taken on the first frame before any palette
      // exists: the root's world X with this entity's own +0x24 and +0x28, plus
      // half its height. The mixture is the original's, not a simplification.
      bandana.anchorFallback = {rootEntity.positionX20, self.positionZ24,
                                self.positionY28 + self.height58 * 0.5f};
      return bandana;
    };
    return environment;
  }

  // FUN_00227798 as the path graph asks it: the height, and which primitive.
  orphen::ported::entity::NavProbeFn PortRuntime::FUN_00227798_navProbe(
      const orphen::ported::psm2::Psm2RuntimeState &map)
  {
    return [&map](float x, float y, float z) -> orphen::ported::entity::NavGroundProbe
    {
      const auto sample = FUN_00227070_sample_ground(map, x, y, z, 0.0f, 0.0f, 2u, 0u);
      orphen::ported::entity::NavGroundProbe result;
      result.height = sample.height;
      result.DAT_00354d4e_packedPrimitive =
          static_cast<std::int16_t>(sample.found ? sample.packedPrimitive : -1);
      return result;
    };
  }

  // FUN_002582d0, driven from FUN_0022a418:374 and from opcode 0xAB.
  //
  // The graph is discovered by probing, so it costs one ground query per
  // primitive edge per side -- about eight per primitive. That is the 65537
  // FUN_00227840 calls the recompiler spike sees during a map load, and it is
  // why this runs once rather than per frame.
  void PortRuntime::FUN_002582d0_build_follower_navmesh()
  {
    const auto &lead = entityPool_.leadPlayer();
    FUN_002582d0_build_follower_navmesh(
        true, orphen::ported::psm2::Vec3{lead.positionX20, lead.positionZ24, lead.positionY28});
  }

  void PortRuntime::FUN_002582d0_build_follower_navmesh(bool reset,
                                                        const orphen::ported::psm2::Vec3 &seed)
  {
    const auto *map = mapViewer_.loadedMap();
    if (map == nullptr)
    {
      return;
    }
    const auto probe = FUN_00227798_navProbe(*map);

    if (reset)
    {
      followerNavmesh_.FUN_00257fc0_reset(
          std::min(map->DAT_003556b0_dRecords78.size(), map->DAT_003556ac_dRecords80.size()));
    }
    followerNavmesh_.FUN_002582d0_build(*map, probe, seed.x, seed.y, seed.z);
    std::cout << "[nav] follower graph " << followerNavmesh_.reachedCount() << "/"
              << followerNavmesh_.size() << " primitives reachable from ("
              << seed.x << ", " << seed.y << ", " << seed.z << ")"
              << (reset ? "" : " (added to the standing graph)") << "\n";
  }

  // FUN_0022a418:318-321. Every entry starts at the lead's spawn position; only
  // the primitive is different here, because the original leaves that halfword
  // holding whatever was in the arena and the port cannot read uninitialised
  // memory on purpose. -1 is what an entity with no cached surface carries, and
  // the follower's scan skips it.
  void PortRuntime::FUN_0022a418_reset_lead_trail()
  {
    const auto &lead = entityPool_.slot(0);
    orphen::ported::entity::ActorEnvironment::LeadTrailPoint seed;
    seed.x = lead.positionX20;
    seed.z = lead.positionZ24;
    seed.groundHeight = lead.positionY28;
    seed.primitive = -1;
    DAT_00355704_leadTrail_.fill(seed);
    DAT_00355708_leadTrailCursor_ = 0;
  }

  // FUN_00224060, called once per frame from FUN_002239c8 between the physics
  // pass and the late script slots.
  void PortRuntime::FUN_00224060_record_lead_trail()
  {
    const auto &lead = entityPool_.slot(0);

    // The gates, in the original's order: +0x04 bit 8, then six states that do
    // not lay a trail, then a cached surface, then that surface's terrain word.
    if ((lead.halfword04 & 0x0008u) != 0)
    {
      return;
    }
    const std::uint16_t state = lead.state60;
    if (state == 0 || state == 10 || state == 0x16 || state == 0x17 || state == 0x18 ||
        state == 0x19)
    {
      return;
    }
    if (lead.groundPrimitive0a < 0)
    {
      return;
    }
    const auto *loadedMap = mapViewer_.loadedMap();
    if (loadedMap == nullptr)
    {
      return;
    }
    const std::size_t recordIndex = static_cast<std::size_t>(lead.groundPrimitive0a) & 0x3FFFu;
    if (recordIndex >= loadedMap->DAT_003556b0_dRecords78.size())
    {
      return;
    }
    if ((loadedMap->DAT_003556b0_dRecords78[recordIndex].terrainFlags & 0x01000000u) != 0)
    {
      return;
    }

    // The newest entry is one behind the cursor, wrapping to the top.
    const std::size_t newest = DAT_00355708_leadTrailCursor_ == 0
                                   ? kLeadTrailCapacity - 1
                                   : static_cast<std::size_t>(DAT_00355708_leadTrailCursor_) - 1;
    const auto &last = DAT_00355704_leadTrail_[newest];
    const float dx = last.x - lead.positionX20;
    const float dz = last.z - lead.positionZ24;
    if (std::sqrt(dx * dx + dz * dz) <= 0.25f)
    {
      return;
    }

    auto &entry = DAT_00355704_leadTrail_[DAT_00355708_leadTrailCursor_];
    entry.x = lead.positionX20;
    entry.z = lead.positionZ24;
    entry.groundHeight = lead.groundHeight4c;
    entry.primitive = lead.groundPrimitive0a;
    ++DAT_00355708_leadTrailCursor_;
    if (DAT_00355708_leadTrailCursor_ > kLeadTrailCapacity - 1)
    {
      DAT_00355708_leadTrailCursor_ = 0;
    }
  }

  // FUN_00255E40, the terrain-hazard respawn. FUN_002557A0 jumps here 0x21
  // frames after the body has sunk out of sight. Every step is the original's,
  // in its order:
  //
  //   1. Walk the lead trail backwards from the newest entry, at most 511 of
  //      them, probing the ground under each with FUN_00227798. The first one
  //      over a primitive carrying neither 0x0800000 nor 0x1000000 wins. None
  //      found: return, and the next frame tries again.
  //   2. The damage. With no opcode 0xD8 record, +0xC2 = 0 and +0xBE = 1: one
  //      point, spent by FUN_00251ED8's mailbox next frame as an ordinary
  //      knockback. With one, FUN_00216128(record, lead, lead) -- the lead hits
  //      itself, its +0x12C swapped for the script's value for the call.
  //   3. Stand the lead on that primitive's centre, 0.2 above the ground there,
  //      facing away from the trail point (+0xC4 is the hit's direction, and the
  //      knockback turns the body to face back along it).
  //   4. Any following party member already touching the lead gets +0x1C4 =
  //      0x1E0 and +0x04 bit 0, which lets the two overlap.
  //   5. Camera eye behind the lead, a 1e-5 nudge in +0x30 so the physics
  //      queries the ground next frame, the cached surface cleared, physics back
  //      on, fade cleared, and the camera sub-mode +0x1B4 saved put back.
  void PortRuntime::FUN_00255e40_respawn_from_hazard()
  {
    using orphen::ported::entity::OriginalEntity;
    auto *loadedMap = mapViewer_.loadedMap();
    if (loadedMap == nullptr)
    {
      return;
    }
    OriginalEntity &lead = entityPool_.leadPlayer();

    const auto probe = [loadedMap](float x, float y, float z) {
      return FUN_00227070_sample_ground(*loadedMap, x, y, z, 0.0f, 0.0f, 2u, 0u);
    };

    std::int32_t cursor = DAT_00355708_leadTrailCursor_;
    const orphen::ported::entity::ActorEnvironment::LeadTrailPoint *chosen = nullptr;
    std::size_t primitive = 0;
    for (std::int32_t remaining = 0x1FF; remaining != 0; --remaining)
    {
      cursor -= 1;
      if (cursor < 0)
      {
        cursor = static_cast<std::int32_t>(kLeadTrailCapacity) - 1;
      }
      const auto &point = DAT_00355704_leadTrail_[static_cast<std::size_t>(cursor)];
      const auto sample = probe(point.x, point.z, point.groundHeight);
      if (!sample.found || sample.packedPrimitive < 0)
      {
        continue;
      }
      const std::size_t index = static_cast<std::size_t>(sample.packedPrimitive) & 0x3FFFu;
      if (index >= loadedMap->DAT_003556b0_dRecords78.size() ||
          index >= loadedMap->DAT_003556ac_dRecords80.size())
      {
        continue;
      }
      if ((loadedMap->DAT_003556b0_dRecords78[index].terrainFlags & 0x01800000u) == 0)
      {
        chosen = &point;
        primitive = index;
        break;
      }
    }
    if (chosen == nullptr)
    {
      return;
    }

    auto &script = sceneScript_.state();
    if (!script.iGpffffb0b8_hazardRecordSet)
    {
      lead.hitFlagsC2 = 0;
      lead.pendingDamageBe = 1;
    }
    else
    {
      const auto blob = sceneScript_.blob();
      const std::uint32_t offset = script.iGpffffb0b8_hazardRecordOffset;
      if (static_cast<std::size_t>(offset) + 4u <= blob.size())
      {
        const std::uint32_t word = static_cast<std::uint32_t>(blob[offset]) |
                                   (static_cast<std::uint32_t>(blob[offset + 1]) << 8) |
                                   (static_cast<std::uint32_t>(blob[offset + 2]) << 16) |
                                   (static_cast<std::uint32_t>(blob[offset + 3]) << 24);
        const std::uint16_t savedPower = lead.attackPower12c;
        lead.attackPower12c = script.uGpffffb0bc_hazardRecordValue;
        orphen::ported::entity::HitScratch scratch;
        orphen::ported::entity::FUN_00216140_apply_hit(
            lead, orphen::ported::resource::HitParameters::unpack(word), lead, 0,
            hitTestEnvironment_, scratch);
        lead.attackPower12c = savedPower;
      }
    }

    lead.hitReactionBc = 0;
    lead.verticalVelocity44 = 0.0f;
    const auto &centre = loadedMap->DAT_003556ac_dRecords80[primitive].center;
    lead.positionX20 = centre.x;
    lead.positionZ24 = centre.y;
    const float ground = probe(centre.x, centre.y, centre.z + 0.5f).height;
    lead.groundHeight4c = ground;
    constexpr float kfGpffff8a20_respawnLift = 0.200000003f; // 0x00352990
    lead.positionY28 = ground + kfGpffff8a20_respawnLift;
    lead.hitDirectionC4 = std::atan2(lead.positionZ24 - chosen->z, lead.positionX20 - chosen->x);

    const int leadClass = orphen::ported::entity::FUN_002298d0_character_class(lead.typeId00);
    for (int index = 0; index < 7; ++index)
    {
      if (index == leadClass || index == 6)
      {
        continue;
      }
      const std::uint16_t member = script.DAT_00343692_partySlots[index];
      if (static_cast<std::uint16_t>(member - 1u) >= 0xFFu)
      {
        continue;
      }
      OriginalEntity &follower = entityPool_.slot(member);
      if (follower.typeId00 != 0x37)
      {
        continue;
      }
      // FUN_0023A4E8: the flat distance between the two.
      const float dx = follower.positionX20 - lead.positionX20;
      const float dz = follower.positionZ24 - lead.positionZ24;
      if (std::sqrt(dx * dx + dz * dz) < lead.radius54 + follower.radius54)
      {
        // +0x1C4 halfword. Nothing in the follower's own code reads it, and
        // nothing found yet clears the +0x04 bit; both are written as the
        // original writes them. alertState1c4 is the same two bytes.
        follower.alertState1c4 = 0x1E0;
        follower.halfword04 = static_cast<std::uint16_t>(follower.halfword04 | 1u);
      }
    }

    fieldCamera_.FUN_00216a18_place_behind(
        lead.facingRadians5c,
        orphen::ported::psm2::Vec3{lead.positionX20, lead.positionZ24, lead.positionY28});
    publishCameraEntity();
    constexpr float kuGpffff8a24_respawnNudge = 9.99999975e-06f; // 0x00352994
    lead.desiredDeltaX30 = kuGpffff8a24_respawnNudge;
    lead.groundPrimitive0a = -1;
    lead.halfword08 = static_cast<std::uint16_t>(lead.halfword08 | 4u);
    lead.halfword04 = static_cast<std::uint16_t>(lead.halfword04 & 0xFEFFu);
    lead.collisionFlags0c &= 0xFFFFFFFEu;
    lead.flagWord6c = 0;
    lead.flagWord70 = 0;
    lead.fadeLevel134 = 0;
    fieldCamera_.cGpffffb6e1_setSubMode(
        static_cast<std::uint8_t>(static_cast<std::int8_t>(lead.climbFace1b4)));
  }

  // The battle VM's view of the world. FUN_0023fd30 builds this on the stack
  // every frame; the port shares one builder because opcode 0xBD method 0x6F
  // needs the same FUN_00244248 path from outside the battle step.
  orphen::ported::battle::BattleEncounter::VmEnvironment PortRuntime::battleVmEnvironment(
      std::uint32_t frameTicks)
  {
    auto &work = sceneScript_.state().DAT_00355060_work;
    orphen::ported::battle::BattleEncounter::VmEnvironment vm;
    vm.pool = &entityPool_;
    vm.scriptVars = work;
    vm.scriptVarCount = orphen::ported::script::SceneScriptState::kWorkWordCount;
    vm.frameTicks = static_cast<std::int32_t>(frameTicks);
    vm.DAT_00354ecc_suspended = battleParty_.DAT_00354ecc();
    vm.sGpffffaf4c_memberCount = battleParty_.DAT_00354ebc_memberCount();
    vm.FUN_00216868_random = [this] { return FUN_00216868_random(); };
    // (&DAT_0031D7B8)[member * 0xF] -- the control block's +0x08.
    vm.DAT_0031d7b8_memberEntity = [this](std::int32_t member) -> std::int32_t {
      if (member < 0 ||
          member >= static_cast<std::int32_t>(orphen::ported::battle::kControlBlockCount))
      {
        return -1;
      }
      return battleParty_.entitySlotAt(
          orphen::ported::battle::BattleTables::controlBlock(
              static_cast<std::uint32_t>(member)) +
          orphen::ported::battle::control::kEntity08);
    };
    // FUN_0023EBA0's control-block half, and the two accessors VM opcode 4
    // needs to reach one. The id it matches is the block's own +0x00, not the
    // member index, and a block with no entity is skipped unless the caller
    // passes the original's second argument.
    vm.FUN_0023eba0_find_control_block = [this](std::uint16_t id,
                                                bool includeDead) -> std::int32_t {
      const auto &tables = battleParty_.tables();
      const std::int32_t count = battleParty_.DAT_00354ebc_memberCount();
      for (std::int32_t member = 0; member < count &&
                                    member < static_cast<std::int32_t>(
                                                 orphen::ported::battle::kControlBlockCount);
           ++member)
      {
        const std::uint32_t block = orphen::ported::battle::BattleTables::controlBlock(
            static_cast<std::uint32_t>(member));
        const bool bound =
            tables.read<std::uint32_t>(block + orphen::ported::battle::control::kEntity08) != 0;
        if (!bound && !includeDead)
        {
          continue;
        }
        if (tables.read<std::uint8_t>(block + orphen::ported::battle::control::kPartySlot00) ==
            static_cast<std::uint8_t>(id))
        {
          return member;
        }
      }
      return -1;
    };
    vm.DAT_0031d7b0_read = [this](std::int32_t member, std::uint32_t offset,
                                  int width) -> std::uint32_t {
      if (member < 0 ||
          member >= static_cast<std::int32_t>(orphen::ported::battle::kControlBlockCount))
      {
        return 0;
      }
      const auto &tables = battleParty_.tables();
      const std::uint32_t address =
          orphen::ported::battle::BattleTables::controlBlock(
              static_cast<std::uint32_t>(member)) +
          offset;
      if (width == 1)
      {
        return tables.read<std::uint8_t>(address);
      }
      if (width == 2)
      {
        return tables.read<std::uint16_t>(address);
      }
      return tables.read<std::uint32_t>(address);
    };
    vm.DAT_0031d7b0_write = [this](std::int32_t member, std::uint32_t offset, int width,
                                   std::uint32_t value) {
      if (member < 0 ||
          member >= static_cast<std::int32_t>(orphen::ported::battle::kControlBlockCount))
      {
        return;
      }
      auto &tables = battleParty_.tables();
      const std::uint32_t address =
          orphen::ported::battle::BattleTables::controlBlock(
              static_cast<std::uint32_t>(member)) +
          offset;
      if (width == 1)
      {
        tables.write<std::uint8_t>(address, static_cast<std::uint8_t>(value));
      }
      else if (width == 2)
      {
        tables.write<std::uint16_t>(address, static_cast<std::uint16_t>(value));
      }
      else
      {
        tables.write<std::uint32_t>(address, value);
      }
    };
    vm.DAT_0031d300_read = [this](std::uint32_t address, int width) -> std::uint32_t {
      const auto &tables = battleParty_.tables();
      if (width == 1)
      {
        return tables.read<std::uint8_t>(address);
      }
      if (width == 2)
      {
        return tables.read<std::uint16_t>(address);
      }
      return tables.read<std::uint32_t>(address);
    };
    vm.DAT_0031d300_write = [this](std::uint32_t address, int width, std::uint32_t value) {
      auto &tables = battleParty_.tables();
      if (width == 1)
      {
        tables.write<std::uint8_t>(address, static_cast<std::uint8_t>(value));
      }
      else if (width == 2)
      {
        tables.write<std::uint16_t>(address, static_cast<std::uint16_t>(value));
      }
      else
      {
        tables.write<std::uint32_t>(address, value);
      }
    };
    vm.DAT_0031da9c_windUpAttack = [this](std::int32_t member) -> bool {
      if (member < 0 ||
          member >= static_cast<std::int32_t>(orphen::ported::battle::kControlBlockCount))
      {
        return false;
      }
      const std::int32_t slot = battleParty_.entitySlotAt(
          orphen::ported::battle::kDAT_0031da9c_attackEntity + static_cast<std::uint32_t>(member) * 4u);
      if (slot < 0 || static_cast<std::size_t>(slot) >= entityPool_.slotCount())
      {
        return false;
      }
      entityPool_.slot(static_cast<std::size_t>(slot)).animationA0 = 2;
      return true;
    };
    vm.iGpffffaf50_markerMode = battleParty_.markers().registered();
    vm.FUN_002481f0_cycle = [this](std::int32_t target) -> std::int32_t {
      return battleParty_.markers().FUN_002481f0_cycle(entityPool_, target, 0, false);
    };
    // FUN_00240870's two reaches outside the encounter: the player's party
    // slot, which a wave trigger's count is compared against, and FUN_002D6C68
    // for the reinforcement it spawns.
    vm.DAT_00354ebe_playerSlot = battleParty_.DAT_00354ebe_playerSlot();
    vm.DAT_00354fc2_battleState = &battleParty_.DAT_00354fc2_mutable();
    vm.FUN_002d6c68_spawn = [this](std::int16_t typeId,
                                   std::int32_t &slot) -> orphen::ported::entity::OriginalEntity * {
      const std::size_t spawned =
          entityPool_.FUN_00265e28_allocate_and_initialize(typeId, descriptorTable_);
      if (spawned >= orphen::ported::entity::kEntitySlotCount)
      {
        std::cout << "[battle] FUN_002d6c68: pool full, no type 0x" << std::hex << typeId
                  << std::dec << " spawned\n";
        slot = -1;
        return nullptr;
      }
      slot = static_cast<std::int32_t>(spawned);
      return &entityPool_.slot(spawned);
    };
    // FUN_00244248's party half. The block is `DAT_0031D780 + slot *
    // 0x3C`, which is controlBlock(slot - 1) + 0x0C, so the pending and
    // current action bytes land on +0x0E and +0x0F exactly as they do on
    // an actor record -- the same 0x0C bias, spelled a second way.
    vm.FUN_00244248_party = [this](std::uint8_t partySlot, std::uint8_t action,
                                   bool force) -> std::int32_t {
      if (partySlot == 0 ||
          partySlot > static_cast<std::uint8_t>(orphen::ported::battle::kControlBlockCount))
      {
        return 0;
      }
      auto &tables = battleParty_.tables();
      const std::uint32_t block = orphen::ported::battle::BattleTables::controlBlock(
          static_cast<std::uint32_t>(partySlot - 1));
      if (!force)
      {
        const std::uint32_t flags =
            tables.read<std::uint32_t>(block + orphen::ported::battle::control::kFlags38);
        const std::int8_t pending = tables.read<std::int8_t>(
            block + orphen::ported::battle::control::kPendingAction0e);
        if ((flags & 1u) != 0 && pending != 0x0A && pending != 0x06)
        {
          if (pending == 0x0B)
          {
            tables.write<std::uint8_t>(
                block + orphen::ported::battle::control::kPendingAction0e, action);
            return 1;
          }
          if (tables.read<std::int8_t>(
                  block + orphen::ported::battle::control::kCurrentAction0f) != 0x06)
          {
            return -1;
          }
        }
      }
      tables.write<std::uint8_t>(block + orphen::ported::battle::control::kPendingAction0e,
                                 action);
      return 1;
    };
    return vm;
  }

  orphen::ported::script::ScriptEnvironment PortRuntime::scriptEnvironment(std::uint32_t frameTicks)
  {
    orphen::ported::script::ScriptEnvironment environment;
    environment.frameNumber = frameCount_;
    environment.DAT_003555d0_collisionGroupMoved = DAT_003555d0_collisionGroupMoved_;
    environment.frameTicks = frameTicks;
    environment.DAT_003555b8_tickCounter = DAT_003555b8_tickCounter_;
    environment.entityPool = &entityPool_;
    environment.descriptors = &descriptorTable_;
    environment.state = &sceneScript_.state();
    // DAT_003551f4 / DAT_003551f0 and the backup pair DAT_00354d80 /
    // DAT_00354d84 the scene change leaves behind, for opcodes 0x3B and 0x3A.
    environment.iGpffffb284_mapSection = DAT_003551f4_sceneSection_;
    environment.uGpffffb280_mapEntry = DAT_003551f0_sceneEntry_;
    environment.uGpffffae10_backupSection = DAT_00354d80_backupSection_;
    environment.uGpffffae14_backupEntry = DAT_00354d84_backupEntry_;
    environment.DAT_00571dc0_screenFade = &DAT_00571dc0_screenFade_;
    environment.DAT_00343878_frameFeedback = &DAT_00343878_frameFeedback_;
    environment.DAT_00356100_screenLayers = &DAT_00356100_screenLayers_;
    environment.DAT_00355054_letterbox = &DAT_00355054_letterbox_;
    environment.map = mapViewer_.loadedMap();

    // Opcode 0xBD methods 0x70 / 0x72.
    environment.FUN_002443f8_start_path =
        [this](std::size_t entitySlot,
               std::span<const orphen::ported::psm2::Vec3> waypoints,
               std::uint32_t duration)
    { return pathFollowers_->FUN_002443f8_start(entitySlot, waypoints, duration); };
    environment.FUN_002445c8_path_progress = [this](std::size_t entitySlot)
    { return pathFollowers_->FUN_002445c8_progress(entitySlot); };

    // Opcode 0xBD methods 1 / 2 / 3 / 0x78, FUN_00242a18's battle half.
    environment.FUN_00242a18_battle_method =
        [this, frameTicks](std::int32_t method, std::size_t entitySlot, std::int32_t arg3,
                           std::int32_t arg4) -> std::uint32_t
    {
      const auto battle = battleEnvironment();
      switch (method)
      {
      case 0x6F:
      {
        // FUN_00244248 takes the entity, not a slot number: its first act is to
        // read +0x95, which is the party slot below 11 and an actor id above.
        // s14_e001 stamps 50 on the crab with object register 0x11 before it
        // ever asks for an action.
        if (entitySlot >= orphen::ported::entity::kEntitySlotCount)
        {
          return 0;
        }
        const std::int32_t entityId =
            static_cast<std::int32_t>(entityPool_.slot(entitySlot).byte95);
        return static_cast<std::uint32_t>(battleEncounter_.FUN_00244248_request_action(
            battleVmEnvironment(frameTicks), entityId, static_cast<std::uint8_t>(arg3),
            arg4 != 0));
      }
      case 1: return battleParty_.FUN_00242de0_end_battle();
      case 2:
        battleTrace_.recordBattleStarted(frameCount_ + 1);
        return battleParty_.FUN_00243f80_start_battle(battle);
      case 3:
        battleTrace_.recordBattleBuilt(frameCount_ + 1);
        return battleParty_.FUN_002432d8_build_battle_party(battle, arg3, arg4);
      case 0x68:
        // FUN_00242cf0: script variable 25 holding 500 is what makes this the
        // *target display* rather than one of the other camera modes, and the
        // battle VM's opcode 12 is what puts 500 there. The port has no VM, so
        // the variable is read straight out of the script's own work memory --
        // s14_e012's master script sets it with the first opcode it runs.
        //
        // 600 is FUN_0023DA10, the close-up on the last enemy down, which a
        // master script asks for once the fight is won; when it reports done
        // the variable goes back to 0 and the script's opcode 5 sub-op 5 lets
        // it move on. 0x1F5 (FUN_0023BF30, a shot over the player's shoulder)
        // and the fallback that steps FUN_00217F38's camera blend are not
        // ported.
        {
          auto &work = sceneScript_.state().DAT_00355060_work;
          if (work[25] == 500)
          {
            battleParty_.FUN_0023c340_target_display(battle, battleEncounter_,
                                                     orphen::ported::kNominalFrameTicks);
          }
          else if (work[25] == 600)
          {
            if (!battleParty_.FUN_0023da10_victory_camera(battle, battleEncounter_,
                                                          orphen::ported::kNominalFrameTicks))
            {
              work[25] = 0;
            }
          }
        }
        return 0;
      case 0x76:
        // FUN_00244BF0. Mode 1's other writes are the smear's: uGpffffb6f1 is
        // DAT_00355661, the target alpha, and DAT_0034387C/E the scale.
        if (battleParty_.FUN_00244bf0_scripted_beat(arg3, &entityPool_))
        {
          DAT_00343878_frameFeedback_.FUN_00264448_set_alpha(0);
          DAT_00343878_frameFeedback_.set_DAT_0034387c_scale(0, 0);
        }
        return 0;
      case 0x78:
        return battleParty_.FUN_00244cc0_equip_spell(static_cast<std::uint32_t>(arg3), arg4,
                                                     sceneScript_.state().DAT_003437b8_itemCounts);
      default: return 0;
      }
    };

    // FUN_0025eb48's stat stamp, and FUN_0023f8b8 behind it. Together these are
    // what turn a group-2 placement into a targetable enemy: the stat record
    // gives it hit points, and the bind puts it in the actor table under the id
    // the placement's +0x0F byte named.
    environment.uGpffffadf8_stats = &characterStats_;
    // FUN_0025BA98's table, and the bank that picks its low group. Together
    // with the damage rows these are what FUN_002F0608 needs to turn a tagged
    // group-4 placement into an element the player can lock onto.
    environment.uGpffffadf4_objectStats = &DAT_00354d64_objectStats_;
    environment.DAT_00355208_mapPropBank = DAT_00355208_mapPropBank_;
    environment.DAT_0058b970_elementDamage = &DAT_0058b970_elementDamage_;
    environment.FUN_0023f8b8_bind_battle_actor = [this](std::size_t entitySlot)
    {
      const std::uint32_t bound =
          battleEncounter_.FUN_0023f8b8_bind_entity(entityPool_, entitySlot, &DAT_00354d6c_hitParameters_);
      if (bound == 0)
      {
        battleTrace_.recordUnboundBattleActor(entityPool_.slot(entitySlot).byte95);
      }
    };

    // FUN_00227070 / FUN_00227798 stand in as the existing PSM2 ground query,
    // the same one the camera uses. `requireOriginalTerrainSample` stays off:
    // script placements are authored, not walked to, so a strict walkability
    // test would reject valid spots. The body, on the other hand, is not
    // optional -- it is the scan band the originals stage, and without it a
    // stacked map answers with the wrong storey.
    const auto *loadedMap = mapViewer_.loadedMap();
    if (loadedMap != nullptr)
    {
      environment.terrainHeight =
          [loadedMap](float x, float y, float feetHeight, float headHeight) -> std::optional<float>
      {
        const Psm2TerrainQueryOptions options{0, false, Psm2ActorBody{feetHeight, headHeight}};
        const auto hit = queryPsm2GroundAt(*loadedMap, x, y, feetHeight, options);
        if (!hit.has_value())
        {
          return std::nullopt;
        }
        return hit->height;
      };

      environment.FUN_00227070_sample_ground =
          [loadedMap](float x, float y, float feetHeight, float bodyHeight, float radius,
                      std::uint16_t entityFlags04, std::uint32_t rejectTerrainMask)
          -> std::optional<orphen::ported::script::ScriptEnvironment::GroundSample>
      {
        const auto sample = orphen::port::FUN_00227070_sample_ground(
            *loadedMap, x, y, feetHeight, bodyHeight, radius, entityFlags04, rejectTerrainMask);
        // No floor is an answer too: FUN_00227070 returns 128 and its callers
        // store that, which sends the thing up out of sight. s11_e011 does it to
        // the first slab once the puzzle is behind the player.
        orphen::ported::script::ScriptEnvironment::GroundSample result;
        result.height = sample.height;
        result.packedPrimitive = static_cast<std::int16_t>(sample.packedPrimitive);
        result.terrainFlagsWinning = sample.terrainFlagsWinning;
        result.terrainFlagsAll = sample.terrainFlagsAll;
        return result;
      };
    }

    // FUN_002589c0's pair of FUN_0020d9c8 calls. Roles 2 and 1 are the bust and
    // the head, the two bones FUN_00257c78 drives when a follower looks at the
    // lead. The role lookup runs against the entity's *restored* type, which is
    // the order the original has it in.
    environment.FUN_0020d9c8_release_look_bones = [this](std::size_t slot)
    {
      if (slot >= DAT_004a7e00_boneOverrides_.size() || slot >= entityPool_.slotCount())
      {
        return;
      }
      const EntityModelBinding *binding =
          modelStore_.bindingForTypeId(entityPool_.slot(slot).effectiveTypeId());
      if (binding == nullptr || binding->model == nullptr)
      {
        return;
      }
      auto &overrides = DAT_004a7e00_boneOverrides_[slot];
      for (const std::uint8_t role : {std::uint8_t{2}, std::uint8_t{1}})
      {
        orphen::ported::model::FUN_0020d9c8_clear_bone_override(
            overrides, orphen::ported::model::FUN_0020dd78_bone_for_role(*binding->model, role));
      }
    };

    // FUN_00263148:16-18, opcode 0xAB. Nothing moves: the graph is flooded
    // again from the point the script names, after a wipe when the mode byte
    // is 0.
    environment.FUN_002582d0_rebuild_follower_graph = [this](bool reset, float x, float y, float z)
    {
      FUN_002582d0_build_follower_navmesh(reset, orphen::ported::psm2::Vec3{x, y, z});
    };

    environment.FUN_002661a8_preload_model = [this](std::uint16_t typeId)
    {
      modelStore_.bindingForTypeId(typeId);
    };

    // FUN_002610a8's three statements. Nothing here loads anything: the request
    // is published and FUN_002239c8_service_scene_change spends it at the top of
    // the next frame.
    environment.FUN_002610a8_request_scene_change = [this](std::int32_t destination)
    {
      const auto &lead = entityPool_.leadPlayer();
      DAT_0031e668_departurePosition_ = {lead.positionX20, lead.positionZ24, lead.positionY28};
      DAT_003551f8_groupEntry_ = destination;
      DAT_003551ec_sceneRequest_ = 0x20001;
    };
    environment.FUN_00261068_return_from_battle = [this]()
    {
      DAT_003551ec_sceneRequest_ = 0x40001;
      DAT_00325340_requestedSpawn_ = DAT_0031e668_departurePosition_;
      requestedSpawnFromSceneDefaults_ = false;
    };

    // FUN_0022b2c0, opcode 0x8C. The map change names its destination outright
    // rather than taking the group-E path 0x8E uses, so it writes the section
    // and the entry and lets the flags carry bit 0x20000 -- or not.
    environment.FUN_0022b2c0_request_map_change =
        [this](std::int32_t section, std::int32_t entry, std::uint32_t flags,
               const orphen::ported::psm2::Vec3 &spawn)
    {
      const auto &lead = entityPool_.leadPlayer();
      DAT_0031e668_departurePosition_ = {lead.positionX20, lead.positionZ24, lead.positionY28};
      // FUN_0022B2C0:8-9 writes DAT_00354d80/84, **not** the DAT_00354d78/7c
      // pair FUN_0022A418:409 keeps. The port had it on the wrong pair, which
      // both clobbered the load comparison early and left opcode 0x3A with
      // nothing to read.
      DAT_00354d80_backupSection_ = DAT_003551f4_sceneSection_;
      DAT_00354d84_backupEntry_ = DAT_003551f0_sceneEntry_;
      DAT_00325340_requestedSpawn_ = spawn;
      requestedSpawnFromSceneDefaults_ = false;
      DAT_003551f4_sceneSection_ = section;
      DAT_003551f0_sceneEntry_ = entry;
      DAT_003551ec_sceneRequest_ = flags | 1u;
    };

    // FUN_0022B298, opcode 0x8A. The departure mask lands in DAT_0035520C and
    // FUN_0022A418:55 averages the *departing* map's floor with it into
    // DAT_00325340, but :208 overwrites that before anything reads it, so the
    // port keeps only the arrival mask.
    environment.FUN_0022b298_request_map_change_to_floor =
        [this](std::int32_t section, std::int32_t entry, std::uint32_t flags,
               std::uint32_t /*departMask*/, std::uint32_t arriveMask)
    {
      DAT_00354d80_backupSection_ = DAT_003551f4_sceneSection_;
      DAT_00354d84_backupEntry_ = DAT_003551f0_sceneEntry_;
      DAT_003551f4_sceneSection_ = section;
      DAT_003551f0_sceneEntry_ = entry;
      DAT_003551ec_sceneRequest_ = flags;
      DAT_00355210_arriveFloorMask_ = arriveMask;
    };
    environment.iGpffffb27c_changePending = [this]() { return DAT_003551ec_sceneRequest_ != 0; };

    // FUN_00265378, opcode 0x13A. One assignment, exactly as in the original --
    // the byte sits until FUN_0022a418 spends it.
    environment.FUN_00265378_request_movie = [this](std::int32_t movieId)
    { DAT_003555d2_movieRequest_ = static_cast<std::int8_t>(movieId); };

    // FUN_0025daf8, opcode 0x3C. One assignment in the original; here it has to
    // reach both readers of DAT_00355208.
    environment.FUN_0025daf8_set_map_prop_bank = [this](std::int32_t bank)
    {
      applyMapPropBank(static_cast<int>(bank));
      std::cout << "[props] scene script set the map-prop bank to " << bank << " (0x3C)\n";
    };

    environment.FUN_00217e18_release_camera = [this](bool restore)
    {
      fieldCamera_.FUN_00217e18_release_manual_camera(restore);
      publishCameraEntity();
    };

    environment.FUN_00217d70_set_manual_camera = [this](const orphen::ported::psm2::Vec3 &eye,
                                                       const orphen::ported::psm2::Vec3 &lookAt)
    {
      fieldCamera_.FUN_00217d70_set_manual_camera(eye, lookAt);
      publishCameraEntity();
    };

    environment.fGpffffad28_followDistance = [this]() { return fieldCamera_.followDistance(); };
    environment.uGpffffad24_followPitch = [this]() { return fieldCamera_.followPitch(); };
    environment.FUN_0025e250_stage_chase_camera =
        [this](const orphen::ported::psm2::Vec3 &goal, float height, float stopDistance, float maxStep)
    { chaseCamera_.FUN_0025e250_stage(goal, height, stopDistance, maxStep, DAT_0058be80_drawnEye_); };
    environment.FUN_0025e420_step_chase_camera = [this]()
    {
      const auto *map = mapViewer_.loadedMap();
      if (map == nullptr)
      {
        return true;
      }
      const bool arrived = chaseCamera_.FUN_0025e420_step(fieldCamera_, followerNavmesh_, *map,
                                                          FUN_00227798_navProbe(*map));
      publishCameraEntity();
      return arrived;
    };

    environment.FUN_00267288_set_camera_submode = [this](std::uint8_t subMode)
    { fieldCamera_.cGpffffb6e1_setSubMode(subMode); };
    environment.FUN_002678d8_keep_view_angles = [this]() { FUN_002678d8_keep_view_angles(); };
    environment.FUN_00267928_restore_view_angles = [this](std::int32_t degrees)
    { FUN_00267928_restore_view_angles(degrees); };
    environment.FUN_002186e0_set_rigid_camera = [this](float distance, float yaw, float pitch)
    { fieldCamera_.FUN_002186e0_setRigidCamera(distance, yaw, pitch); };
    // The remap table is the identity, so the raw pressed word stands in for
    // the mapped one.
    environment.uGpffffb68a_pressedActions = uGpffffb686_pressedPad_;

    environment.FUN_00217d40_set_eye = [this](const orphen::ported::psm2::Vec3 &eye)
    {
      fieldCamera_.FUN_00217d40_set_eye(eye);
      publishCameraEntity();
    };

    environment.DAT_0058c0a8_place_camera_entity =
        [this](const orphen::ported::psm2::Vec3 &eye, float groundHeight)
    { fieldCamera_.DAT_0058c0a8_place(eye, groundHeight); };

    environment.FUN_00217d10_set_look_at = [this](const orphen::ported::psm2::Vec3 &lookAt)
    { fieldCamera_.FUN_00217d10_set_look_at(lookAt); };

    // FUN_00261fd8's loop, opcode 0xA7. iGpffffb718 is the record count and
    // iGpffffb740 the base, so this is every 0x78 record in the loaded map.
    // FUN_0020dc88's palette lookup for opcode 0x64. DAT_00357e00 is the port's
    // per-slot palette store, rebuilt by publishSceneObjectViews, so the point
    // resolves against the pose the parent was drawn at last frame -- which is
    // the same one-frame lag the original has.
    environment.FUN_0020dc88_bone_point =
        [this](std::size_t parentSlot, int bone,
               orphen::ported::psm2::Vec3 localPoint) -> std::optional<orphen::ported::psm2::Vec3>
    {
      if (parentSlot >= DAT_00357e00_bonePalettes_.size())
      {
        return std::nullopt;
      }
      const auto &palette = DAT_00357e00_bonePalettes_[parentSlot];
      if (palette.empty())
      {
        return std::nullopt;
      }
      const auto &parent = entityPool_.slot(parentSlot);
      return orphen::ported::model::FUN_0020dc88_bone_point(
          palette, bone < 0 ? 0u : static_cast<std::size_t>(bone), localPoint,
          {parent.positionX20, parent.positionZ24, parent.positionY28});
    };

    environment.FUN_00261fd8_retag_primitives = [this](std::uint32_t mask, std::uint32_t topNibble)
    {
      auto *map = mapViewer_.loadedMap();
      if (map == nullptr)
      {
        return;
      }
      for (auto &record78 : map->DAT_003556b0_dRecords78)
      {
        if ((record78.terrainFlags & mask) != 0)
        {
          record78.terrainFlags = (record78.terrainFlags & 0x0FFFFFFFu) | (topNibble << 28);
        }
      }
    };

    environment.FUN_00217f38_step_camera_path = [this](int elapsedFrames, int durationFrames)
    {
      fieldCamera_.FUN_00217f38_step_camera_path(elapsedFrames, durationFrames);
      publishCameraEntity();
    };

    environment.FUN_00218158_step_camera_path = [this](int elapsedFrames, int durationFrames)
    {
      fieldCamera_.FUN_00218158_step_camera_path(elapsedFrames, durationFrames);
      publishCameraEntity();
    };

    environment.DAT_00355700_globalFadeCap = &DAT_00355700_globalFadeCap_;
    environment.FUN_00217fe8_set_camera_path =
        [this](std::span<const orphen::ported::psm2::Vec3> eyePoints,
               std::span<const float> rollValues,
               std::span<const float> zoomScales,
               std::span<const orphen::ported::psm2::Vec3> lookAtPoints)
    {
      fieldCamera_.FUN_00217fe8_set_camera_path(eyePoints, rollValues, zoomScales, lookAtPoints);
      publishCameraEntity();
    };

    // FUN_00265000:11 and its FUN_002686A0 tail. The mode is read at the top
    // of the next frame, as FUN_002239C8:126 reads it.
    environment.FUN_00265000_raise_save_prompt = [this]
    {
      savePrompt_.raise();
      DAT_00354d2c_gameMode_ = static_cast<std::uint32_t>(orphen::ported::scene::kGameModeSavePrompt);
      DAT_00342a70_mappedActions_.reset();
    };

    environment.FUN_00237b38_start_dialogue = [this](std::uint32_t blobOffset)
    {
      if (blobOffset == 0)
      {
        dialogueStream_.FUN_00237b38_terminate(sceneScript_.state());
        return;
      }
      const auto bounds = sceneScript_.dialogueRecordBounds(blobOffset);
      dialogueStream_.setExternalVoiceBusy(DAT_00356788_voiceHoldTicks_ != 0);
      dialogueStream_.FUN_00237b38_start(sceneScript_.blob(), bounds.first, bounds.second,
                                         sceneScript_.state());
      const auto &entry = dialogueStream_.log().back();
      std::cout << "[dialogue] " << dialogueStream_.speaker() << ": \"" << dialogueStream_.line()
                << "\"  (voice " << entry.voiceId << ", " << entry.holdFrames << 'f'
                << (entry.measured ? ""
                    : !entry.options.empty()
                        ? ", menu"
                        : (entry.holdFrames == 0 ? ", empty" : ", estimated"))
                << ")\n";
      if (!entry.options.empty())
      {
        std::cout << "[dialogue] choice -> work[" << entry.choiceWorkIndex << "]:";
        for (std::size_t option = 0; option < entry.options.size(); ++option)
        {
          std::cout << ' ' << (option + 1) << '=' << entry.options[option];
        }
        std::cout << "  (waiting for Cross)\n";
      }

      // What the record's 0x18 started. Only worth reading when something is
      // going to mix it -- decoding is otherwise a megabyte of work per line
      // thrown away, and a headless run does not want it.
      if (voiceAudioEnabled_ && entry.voiceId != 0 && voiceIndex_.hasAudio())
      {
        const std::vector<std::uint8_t> adpcm = voiceIndex_.readClipAdpcm(entry.voiceId);
        if (!adpcm.empty())
        {
          soundEngine_.FUN_00207010_play_voice_line(
              orphen::ported::sound::decodePsAdpcm(adpcm).samples,
              static_cast<float>(orphen::ported::sound::kVoiceSampleRate));
        }
      }
    };

    environment.FUN_00237c60_dialogue_busy = [this]() { return dialogueStream_.FUN_00237c60_busy(); };
    environment.FUN_00237c70_dialogue_complete = [this]() {
      return dialogueStream_.FUN_00237c70_complete();
    };

    environment.cameraPose = [this]() {
      orphen::ported::script::ScriptEnvironment::CameraPose pose;
      pose.eye = fieldCamera_.pose().eye;
      pose.lookAt = fieldCamera_.pose().target;
      pose.subMode = fieldCamera_.cGpffffb6e1_subMode();
      return pose;
    };

    environment.FUN_00218230_set_zoom = [this](float zoomLog2)
    { fieldCamera_.setZoomLog2(zoomLog2); };

    environment.set_uGpffffb6dc_roll = [this](float radians) { fieldCamera_.setRoll(radians); };

    environment.FUN_00216868_random = [this]() -> std::uint32_t { return FUN_00216868_random(); };

    environment.FUN_00267d38_play_at_entity = [this](std::uint16_t cue, std::size_t slot)
    {
      const auto &entity = entityPool_.slot(slot);
      soundEngine_.FUN_00267d38_play_at(cue, entity.positionX20, entity.positionZ24, entity.positionY28);
    };

    environment.FUN_00267d88_play_at_entity =
        [this](std::uint16_t cue, std::size_t slot, int volume)
    {
      const auto &entity = entityPool_.slot(slot);
      soundEngine_.FUN_00267a80_play_at(cue, entity.positionX20, entity.positionZ24,
                                        entity.positionY28, volume);
    };

    environment.FUN_00267a80_play_at_point =
        [this](std::uint16_t cue, float x, float y, float z, int scale)
    { soundEngine_.FUN_00267a80_play_at(cue, x, y, z, scale); };

    // Opcodes 0x132..0x137, the script's voice channel. The same DAT_00356480
    // cache and the same FUN_00206F08 read the battle module's spell lines go
    // through, so a script line and a spell line cannot disagree about which
    // bank is armed on a channel.
    environment.FUN_00206ae0_cache_voice = [this](std::uint32_t bankId, std::uint32_t channel)
    {
      if (channel >= std::size(DAT_00356480_voiceBankCache_))
      {
        return false;
      }
      DAT_00356480_voiceBankCache_[channel] = bankId;
      return true;
    };
    environment.FUN_00206c28_voice_load_idle = [] { return true; };
    environment.FUN_00206a90_voice_busy = [this] { return FUN_00206a90_voice_busy(); };
    environment.FUN_00206f08_play_voice = [this](std::uint32_t channel, std::uint32_t clipIndex)
    { return FUN_00206f08_play_voice_clip(channel, clipIndex); };
    environment.FUN_00206d98_play_voice = [this](std::uint32_t channel)
    {
      // FUN_00206D98 plays the *whole* cached entry. FUN_00206F08's directory
      // read falls back to exactly that for clip 0 on an entry with no
      // directory, which is what an ordinary narrated line is.
      return FUN_00206f08_play_voice_clip(channel, 0);
    };

    // FUN_0025b778's two debug lines. The gate byte travels with the
    // environment so the check stays where the original makes it.
    environment.DAT_003555dd_debugDisplay = DAT_003555dd_debugDisplay_;
    environment.DAT_003555d3_groupEScene = DAT_003555d3_groupEScene_;
    environment.FUN_002681c0_subprocLine = [this](int slot, std::int32_t subprocId)
    { DAT_00572c38_debugText_.FUN_002681c0_printf("Subproc:%3d [%5d]\n", slot, subprocId); };
    // FUN_0022dcf0 by way of opcode 0x94.
    environment.FUN_0022dcf0_shake_camera = [this](float magnitude, std::int16_t durationTicks)
    { DAT_00355664_cameraShake_.FUN_0022dcf0_request(magnitude, durationTicks); };

    environment.FUN_002681c0_sceneWorkLine = [this](int index, std::uint32_t value)
    {
      DAT_00572c38_debugText_.FUN_002681c0_printf(" %02d:%d(%X)\n", index,
                                                  static_cast<int>(value), value);
    };

    // Opcodes 0x10B / 0x10A / 0x10C into the DAT_00355A9C dust pool. Same pool
    // and the same seeded roll the crab's impacts draw from, so a script burst
    // and an actor burst stay in one deterministic stream.
    {
      auto roll = [this] { return FUN_00216868_random(); };
      environment.FUN_002198a0_spawn_dust_ring =
          [this, roll](const orphen::ported::script::ScriptDustBurst &burst)
      {
        DAT_00355a9c_dust_.FUN_002198a0_spawn_script_ring(
            burst.x, burst.y, burst.z, burst.size, burst.jitterX, burst.jitterY, burst.radius,
            burst.lifeSpread, burst.outerCount, burst.innerCount, roll);
      };
      environment.FUN_00219fc8_spawn_dust_scatter =
          [this, roll](const orphen::ported::script::ScriptDustBurst &burst)
      {
        DAT_00355a9c_dust_.FUN_00219fc8_spawn_script_scatter(
            burst.x, burst.y, burst.z, burst.size, burst.jitterX, burst.jitterY, burst.lifeSpread,
            burst.innerCount, roll);
      };
      environment.FUN_00219d60_spawn_dust_ring_coloured =
          [this, roll](const orphen::ported::script::ScriptDustBurst &burst)
      {
        DAT_00355a9c_dust_.FUN_00219d60_spawn_script_ring_coloured(
            burst.x, burst.y, burst.z, burst.size, burst.jitterX, burst.jitterY, burst.radius,
            burst.lifeSpread, burst.outerCount, burst.innerCount, burst.colour, burst.shape, roll);
      };

      // Opcode 0x10D into the DAT_00355B58 spray pool. FUN_0021E088 folds the
      // *current* frame delta into the rise at spawn time rather than at each
      // step, so the burst needs the tick count the scene script is running
      // under, not the one the step will later see.
      environment.FUN_0021e088_spawn_spray =
          [this, roll, frameTicks](const orphen::ported::script::ScriptSprayBurst &burst)
      {
        DAT_00355b58_spray_.FUN_0021e088_spawn(burst.rise, burst.x, burst.y, burst.z, burst.count,
                                               burst.speedRange, burst.lifeUnit, burst.mode,
                                               burst.colour, frameTicks, roll);
      };

      // Opcodes 0x110 and 0x111 into the DAT_0054F080 smoke cloud. Only 0x110
      // reseeds; FUN_00212D60 changes the parameters and leaves the records
      // where the last arm put them.
      environment.FUN_00212db0_arm_smoke =
          [this, roll](const orphen::ported::script::ScriptSmokeCloud &cloud)
      {
        if (cloud.reseed)
        {
          const auto &lead = entityPool_.leadPlayer();
          DAT_0054f080_smoke_.FUN_00212db0_arm(
              cloud.count, cloud.colour, cloud.scale,
              {lead.positionX20, lead.positionZ24, lead.positionY28}, roll);
        }
        else
        {
          DAT_0054f080_smoke_.FUN_00212d60_set(cloud.count, cloud.colour, cloud.scale);
        }
        // Only the reseed is worth a line. s01_e014 ramps the colour and the
        // alpha ceiling with a 0x111 every frame -- 98 of them in that one
        // cutscene -- and a line each would bury everything else.
        if (cloud.reseed)
        {
          std::cout << "[smoke] cloud armed (0x110): "
                    << DAT_0054f080_smoke_.DAT_00354c5c_count() << " particles, colour 0x"
                    << std::hex << cloud.colour << std::dec << ", scale "
                    << DAT_0054f080_smoke_.DAT_00355a48_scale()
                    << "; slot 0x2A bank 0, see original_smoke_cloud.h\n";
        }
      };

      // Opcode 0x10F into the DAT_00355B60 fountain pool.
      environment.FUN_0021ed50_spawn_fountain =
          [this, roll](const orphen::ported::script::ScriptFountainBurst &burst)
      {
        DAT_00355b60_fountain_.FUN_0021ed50_spawn(
            burst.rise, burst.fall, burst.drift, burst.speedRange, burst.zJitterRange, burst.size,
            burst.x, burst.y, burst.z, burst.count, burst.lifeUnit, burst.loop,
            burst.cameraRelative, burst.colour, roll);
      };

      // Opcodes 0x114 / 0x115 into the DAT_00355B80 pool. The release is
      // handed the hit sparks' active-group byte on purpose: FUN_002218F0
      // decrements gp-0x43F4, which is theirs and not this pool's.
      environment.FUN_00220f70_spawn_gather =
          [this, roll](const orphen::ported::script::ScriptGatherBurst &burst)
      {
        DAT_00355b80_gather_.FUN_00220f70_spawn(burst.x, burst.y, burst.z, burst.speed,
                                                burst.radiusRange, burst.yaw, burst.pitch,
                                                burst.spread, burst.count, burst.colour,
                                                burst.size, roll);
      };
      environment.FUN_00262d88_set_fountain_gate = [this](std::uint32_t value)
      { DAT_00355b60_fountain_.FUN_00262d88_set_gate(value != 0); };

      // Opcode 0x109 into the DAT_00355B50 haze field.
      environment.FUN_0021bd30_arm_haze =
          [this](const orphen::ported::script::ScriptHazeField &field)
      {
        DAT_00355b50_haze_.FUN_0021bd30_arm(field.size, field.speed, field.angle, field.count,
                                            field.magnitude, field.entityIndex);
      };
      // Opcode 0x10E into the puGpffffbbfc plume emitters. FUN_00262A98 hands
      // FUN_0021F6E8 nine of its ten operands; the tenth, the drift, only
      // exists on FUN_0021F7A8, which nothing in the script reaches.
      environment.FUN_0021f6e8_open_plume =
          [this](const orphen::ported::script::ScriptPlumeEmitter &plume)
      {
        orphen::ported::entity::PlumeEmitterSpawn spawn;
        spawn.riseSpeed = plume.riseSpeed;
        spawn.size = plume.size;
        spawn.writeDrift = false;
        spawn.x = plume.x;
        spawn.y = plume.y;
        spawn.z = plume.z;
        spawn.burstCount = plume.burstCount;
        spawn.lifeUnits = plume.lifeUnits;
        spawn.cycles = plume.cycles;
        spawn.mode = plume.mode;
        spawn.colour = plume.colour;
        DAT_00355b6c_plumes_.FUN_0021f6e8_open_emitter(spawn);
      };
      // Opcode 0x102 into the uGpffffbb50 rain.
      environment.FUN_0021ac00_arm_rain =
          [this](const orphen::ported::script::ScriptRainField &field)
      {
        DAT_00355ac0_rain_.FUN_0021ac00_arm(field.length, field.fall, field.rotateX,
                                            field.rotateZ, field.count, field.magnitude,
                                            field.height, field.entityIndex);
      };
      // Opcode 0x104 into the DAT_00355AE0 snow.
      environment.FUN_0021b4b8_arm_snow =
          [this](const orphen::ported::script::ScriptSnowField &field)
      {
        DAT_00355ae0_snow_.FUN_0021b4b8_arm(field.fall, field.rotateX, field.rotateZ,
                                            field.count, field.magnitude, field.height,
                                            field.entityIndex);
      };
      // Opcode 0x100. **The inline byte is 1-based**: FUN_002620A8 does
      // `index = byte - 1` and rejects anything outside 1..6, so byte 1 is the
      // rain's uGpffffad38 and byte 5 the haze field's uGpffffad48. Selectors 1
      // and 5 name pools this port has.
      environment.FUN_002620a8_clear_pool_gate = [this](std::uint8_t selector)
      {
        if (selector == 1)
        {
          DAT_00355ac0_rain_.FUN_002620a8_clear_gate();
        }
        if (selector == 2)
        {
          DAT_00355ae0_snow_.FUN_002620a8_clear_gate();
        }
        if (selector == 5)
        {
          DAT_00355b50_haze_.FUN_002620a8_clear_gate();
        }
      };
      // Opcode 0x67. The look-at needs an ActorEnvironment, which only the
      // runtime can build, so it arrives as a callback like the path-follow
      // pair beside it.
      environment.FUN_00257c78_look_at = [this, frameTicks](std::size_t entitySlot, float targetX,
                                                            float targetZ, int overrideFrames)
      {
        if (entitySlot >= orphen::ported::entity::kEntitySlotCount)
        {
          return;
        }
        orphen::ported::entity::FUN_00257c78_look_at_entity(
            entityPool_.slot(entitySlot), actorEnvironment(frameTicks), entitySlot, targetX,
            targetZ, overrideFrames);
      };
      environment.FUN_002218f0_release_gather = [this](std::int8_t group)
      {
        DAT_00355b80_gather_.FUN_002218f0_release(
            group, &DAT_00355b74_hitSparks_.DAT_00355b7c_activeGroupsRef());
      };
    }

    environment.FUN_00205d90_play_music_slot = [this](std::size_t slot, int fader)
    { soundEngine_.FUN_00205d90_play_slot(slot, fader); };
    environment.FUN_002063c8_ramp_music_up = [this](std::size_t slot, int speed, int fader)
    { soundEngine_.FUN_002063c8_ramp_up_slot(slot, speed, fader); };
    environment.FUN_00206260_ramp_music_down = [this](std::size_t slot, int speed, int fader)
    { soundEngine_.FUN_00206260_ramp_down_slot(slot, speed, fader); };
    environment.FUN_002060a8_set_music_fader = [this](std::size_t slot, int fader)
    { soundEngine_.FUN_002060a8_set_slot_fader(slot, fader); };
    environment.FUN_00206238_music_slot_ramping = [this](std::size_t slot)
    { return soundEngine_.slotRamping(slot); };
    environment.FUN_00205f40_stop_music_slot = [this](std::size_t slot)
    { soundEngine_.FUN_00205f40_stop_slot(slot); };

    environment.FUN_00213640_set_bandana = [this](std::int32_t mode)
    {
      orphen::ported::entity::FUN_00213640_set_bandana_mode(
          entityPool_, DAT_004a7e00_boneOverrides_[orphen::ported::entity::kBandanaSlot], mode);
    };

    // FUN_0020dd78 for opcode 0x140, which needs the parsed submesh table.
    environment.FUN_0020dd78_bone_for_role = [this](std::size_t slot, std::uint8_t role) -> std::size_t
    {
      if (slot >= entityPool_.slotCount())
      {
        return 0;
      }
      const EntityModelBinding *binding =
          modelStore_.bindingForTypeId(entityPool_.slot(slot).effectiveTypeId());
      if (binding == nullptr || binding->model == nullptr)
      {
        return 0;
      }
      // The original returns 0 on a miss too, so a model with no role 6 attaches
      // at bone 0 rather than not attaching.
      return orphen::ported::model::FUN_0020dd78_bone_for_role(*binding->model, role);
    };

    // Opcodes 0xB1..0xB4. The sample is the same frame-0 read the actor loop's
    // FUN_0020da68 hook does.
    environment.FUN_0020da68_sample_bone_pose =
        [this](std::size_t slot, std::size_t bone, std::uint16_t animation)
        -> std::optional<std::array<float, orphen::ported::model::kPoseFieldCount>>
    {
      if (slot >= entityPool_.slotCount())
      {
        return std::nullopt;
      }
      const EntityModelBinding *binding =
          modelStore_.bindingForTypeId(entityPool_.slot(slot).effectiveTypeId());
      if (binding == nullptr || binding->model == nullptr)
      {
        return std::nullopt;
      }
      const auto &model = *binding->model;
      const std::uint16_t column =
          orphen::ported::model::firstPoseColumnForAnimation(model, model.blob, animation);
      const orphen::ported::model::BonePose pose =
          orphen::ported::model::FUN_0020d378_sample_bone(model, model.blob, bone, column);
      return std::array<float, orphen::ported::model::kPoseFieldCount>{
          pose.rotationRadians.x, pose.rotationRadians.y, pose.rotationRadians.z,
          pose.translation.x,     pose.translation.y,     pose.translation.z,
          pose.scale};
    };
    environment.FUN_0020d8c0_set_bone_override =
        [this](std::size_t slot, std::size_t bone,
               const std::array<float, orphen::ported::model::kPoseFieldCount> &pose,
               int durationFrames)
    {
      if (slot < DAT_004a7e00_boneOverrides_.size())
      {
        orphen::ported::model::FUN_0020d8c0_set_bone_override(DAT_004a7e00_boneOverrides_[slot],
                                                              bone, pose, durationFrames);
      }
    };
    environment.FUN_0020d9c8_clear_bone_override = [this](std::size_t slot, std::size_t bone)
    {
      if (slot < DAT_004a7e00_boneOverrides_.size())
      {
        orphen::ported::model::FUN_0020d9c8_clear_bone_override(DAT_004a7e00_boneOverrides_[slot],
                                                                bone);
      }
    };

    // Opcode 0x13F calls FUN_002d2f40 itself rather than waiting for the actor
    // loop, so the script reaches it through the same actor environment the
    // loop would have used.
    environment.FUN_002d2f40_build_closeup_rig =
        [this](std::size_t slot) -> std::optional<std::pair<std::int32_t, std::int32_t>>
    {
      if (slot >= entityPool_.slotCount())
      {
        return std::nullopt;
      }
      auto &entity = entityPool_.slot(slot);
      orphen::ported::entity::FUN_002d2f40_build_closeup_rig(
          entity, slot, actorEnvironment(orphen::ported::kNominalFrameTicks));
      if (entity.rigBust19c < 0 || entity.rigHair198 < 0)
      {
        return std::nullopt;
      }
      return std::make_pair(entity.rigBust19c, entity.rigHair198);
    };

    // FUN_0020dc38, run `count` times. Entity +0x168 lives in the runtime's
    // override table, alongside the DAT_004a7e00 block it shares a struct with.
    environment.FUN_0020dc38_hide_bones = [this](std::size_t slot, int firstBone, int count)
    {
      if (slot >= DAT_004a7e00_boneOverrides_.size())
      {
        return;
      }
      auto &state = DAT_004a7e00_boneOverrides_[slot];
      for (int index = 0; index < count; ++index)
      {
        const int bone = firstBone + index;
        if (bone < 0)
        {
          continue;
        }
        orphen::ported::model::FUN_0020dc38_hide_bone(state, static_cast<std::size_t>(bone));
      }
    };

    // FUN_0022dbc8 / FUN_0022dc68, opcodes 0xA4 and 0xA6. Both walk the two
    // primitive tables in lockstep against the 0x78 record's +0x04 group mask.
    environment.FUN_0022dbc8_show_map_primitives = [this](std::uint32_t groupMask, bool visible)
    {
      auto *map = mapViewer_.loadedMap();
      if (map == nullptr)
      {
        return;
      }
      const std::size_t count =
          std::min(map->DAT_003556ac_dRecords80.size(), map->DAT_003556b0_dRecords78.size());
      for (std::size_t index = 0; index < count; ++index)
      {
        if ((map->DAT_003556b0_dRecords78[index].terrainFlags & groupMask) == 0)
        {
          continue;
        }
        auto &flags = map->DAT_003556ac_dRecords80[index].primitiveFlags;
        // The byte-zero branch ORs the bit in, and 0x20 is the *hidden* bit, so
        // "off" sets it. FUN_00209140 skips the primitive outright once it is.
        flags = visible ? (flags & ~orphen::ported::render::visibility::kHiddenBit)
                        : (flags | orphen::ported::render::visibility::kHiddenBit);
      }
    };

    // FUN_0022cd88 / FUN_00265200, opcodes 0xE5 and 0xE6: the four background
    // model descriptors at DAT_00345A18. See
    // ported/render/original_background_model.h.
    environment.FUN_0022cd88_load_background_model =
        [this](std::int16_t resourceId, std::int32_t slot)
    { FUN_0022cd88_load_background_model(resourceId, slot); };
    environment.FUN_00265200_set_background_slot =
        [this](std::int32_t slot, std::uint8_t shade, float angleZ)
    { FUN_00265200_set_background_slot(slot, shade, angleZ); };

    // FUN_002257c0 through opcode 0x117: the map's own UV animation block.
    // The original's index is one-based -- FUN_002257c0 writes
    // `base + index * 10 + 1`, and the records start four bytes past the base
    // pointer, so index 1 lands on record 0's +0x07 -- and index 0 returns
    // without writing anything.
    environment.FUN_002257c0_set_map_uv_track = [this](std::uint32_t track, std::uint8_t value)
    {
      auto *map = mapViewer_.loadedMap();
      if (map == nullptr || track == 0)
      {
        return;
      }
      const std::size_t index = static_cast<std::size_t>(track) - 1u;
      if (index < map->DAT_003556f4_uvAnimation.size())
      {
        map->DAT_003556f4_uvAnimation[index].flags = value;
      }
    };

    environment.FUN_002257c0_set_entity_uv_track =
        [this](std::size_t slot, std::uint32_t track, std::uint8_t value)
    {
      EntityModelBinding *binding =
          modelStore_.bindingForTypeId(entityPool_.slot(slot).effectiveTypeId());
      if (binding == nullptr || track == 0)
      {
        return;
      }
      auto &tracks = binding->uvAnimation[slot & 3u];
      if (track <= tracks.size())
      {
        tracks[track - 1u].flags = value;
      }
    };

    // FUN_002257e0 through opcode 0x11A: (u, v) of one track onto another.
    // The original indexes `base + 4 + (index - 1) * 10` with no bound check;
    // the port drops an index past the block instead of writing past it.
    environment.FUN_002257e0_copy_map_uv_offset = [this](std::uint32_t from, std::uint32_t to)
    {
      auto *map = mapViewer_.loadedMap();
      if (map == nullptr || from == 0 || to == 0)
      {
        return;
      }
      auto &tracks = map->DAT_003556f4_uvAnimation;
      if (from > tracks.size() || to > tracks.size())
      {
        return;
      }
      tracks[to - 1u].u = tracks[from - 1u].u;
      tracks[to - 1u].v = tracks[from - 1u].v;
    };

    environment.FUN_00225740_reset_map_uv_track = [this](std::int32_t track)
    {
      auto *map = mapViewer_.loadedMap();
      if (map == nullptr || track == 0)
      {
        return;
      }
      auto &tracks = map->DAT_003556f4_uvAnimation;
      const auto rewind = [](orphen::ported::psm2::UvAnimationTrack &entry)
      {
        entry.u = 0;
        entry.v = 0;
        entry.timer = 0;
        entry.frameIndex = 0xff;
        entry.link = 0;
        entry.repeat = 0;
      };
      if (track < 0)
      {
        for (auto &entry : tracks)
        {
          rewind(entry);
        }
      }
      else if (static_cast<std::size_t>(track) <= tracks.size())
      {
        rewind(tracks[static_cast<std::size_t>(track) - 1u]);
      }
    };

    environment.cGpffffb6e4_free_look = [this] { return fieldCamera_.cGpffffb6e4_freeLook(); };
    environment.DAT_00355657_set_blur_level = [this](std::uint8_t level) { DAT_00355657_blurLevel_ = level; };

    environment.FUN_002148a8_script_hit_test = [this, frameTicks](std::size_t slot, std::uint32_t packed)
    {
      const auto hitEnvironment = hitTestEnvironment(frameTicks);
      return orphen::ported::entity::FUN_002148a8_swept_hit_test(
          entityPool_.slot(slot), slot, orphen::ported::resource::HitParameters::unpack(packed),
          hitEnvironment);
    };

    environment.FUN_0022dc68_enable_map_terrain = [this](std::uint32_t groupMask, bool solid)
    { FUN_0022dc68_enable_map_terrain(groupMask, solid); };

    // FUN_0022DB50 (opcode 0xA5). The test and the write are the same word, so
    // a record whose only matching bit is the one being cleared drops out of
    // the group.
    environment.FUN_0022db50_mask_map_terrain = [this](std::uint32_t groupMask, bool on, std::uint32_t bits)
    {
      auto *map = mapViewer_.loadedMap();
      if (map == nullptr)
      {
        return;
      }
      for (auto &record78 : map->DAT_003556b0_dRecords78)
      {
        if ((record78.terrainFlags & groupMask) == 0)
        {
          continue;
        }
        record78.terrainFlags = on ? (record78.terrainFlags | bits) : (record78.terrainFlags & ~bits);
      }
    };

    // FUN_00260738's two writes, opcodes 0x7D and 0x7E, and the same pair
    // FUN_002676d8 reaches through opcode 0xBE. The map has to be mutable
    // here, which ScriptEnvironment::map is not, so it goes through a callback.
    environment.FUN_00260738_move_collision_group =
        [this](std::uint32_t group, std::uint8_t channel, float value, bool rotation)
    {
      auto *map = mapViewer_.loadedMap();
      if (map == nullptr)
      {
        return;
      }
      if (rotation)
      {
        orphen::ported::psm2::FUN_00260738_set_group_rotation(*map, group, channel, value);
        return;
      }
      orphen::ported::psm2::FUN_00260738_set_group_translation(*map, group, channel, value);
    };

    environment.FUN_00260958_wave_collision_group =
        [this, frameTicks](std::uint32_t group, std::uint8_t channel, float rate, float offset,
                           bool rotation)
    {
      if (auto *map = mapViewer_.loadedMap())
      {
        orphen::ported::psm2::FUN_00260958_wave_group(*map, group, channel, rate, offset, rotation,
                                                      frameTicks);
      }
    };

    // FUN_00265EC0 itself, which opcode 0x5C is a wrapper around and which the
    // 0x142 binding below reaches one layer down. EntityPool::releaseSlot is the
    // map-load blank and is not a substitute: this frees the dynamic light slot
    // and cascades through the whole parented subtree.
    environment.FUN_00265ec0_destroy_entity = [this](std::size_t slot)
    {
      orphen::ported::entity::FUN_00265ec0_destroy_entity(
          slot, entityPool_, &sceneScript_.state().DAT_00343888_lights);
    };

    // FUN_00251e40 on whatever slot opcode 0xB0 hands it. The same rope reset
    // the other two builders do: slot 4 is a fresh entity, so its chains and
    // +0x168 start from nothing.
    environment.FUN_00251e40_attach_bandana = [this](std::size_t slot)
    {
      if (slot >= entityPool_.slotCount())
      {
        return;
      }
      const EntityModelBinding *ownerBinding =
          modelStore_.bindingForTypeId(entityPool_.slot(slot).effectiveTypeId());
      if (orphen::ported::entity::FUN_00251e40_attach_bandana(
              entityPool_, slot, descriptorTable_,
              ownerBinding != nullptr ? ownerBinding->model : nullptr))
      {
        DAT_0054ee00_bandana_ = orphen::ported::entity::BandanaState{};
        DAT_004a7e00_boneOverrides_[orphen::ported::entity::kBandanaSlot].reset();
      }
    };

    // FUN_002606d0's body, opcode 0x142.
    environment.FUN_002606d0_detach_children = [this](std::size_t slot)
    {
      if (slot >= entityPool_.slotCount())
      {
        return;
      }

      // FUN_00265f70: every slot whose +0x192 names this one, released through
      // FUN_00265ec0 -- which runs FUN_00265f70 again on its way out, so the
      // whole subtree comes down with its root. s01_e012 needs that: the head is
      // parented to the character and a second layer is parented to the head.
      // The original's status test is `> 0`, so a slot merely reserved by
      // FUN_00265dc0 is not swept up.
      //
      // The recursion, the light slot and the `+0x168` clear all live in
      // FUN_00265EC0 now, so this only has to find the first layer. Walking the
      // subtree here with a bare pool release was the same divergence opcode
      // 0x5C had: the grandchildren survived and the light slots leaked.
      for (std::size_t child = 0; child < entityPool_.slotCount(); ++child)
      {
        if (child == slot ||
            entityPool_.status(child) != orphen::ported::entity::SlotStatus::ScriptSpawned ||
            entityPool_.slot(child).parentSlot192 != static_cast<std::int16_t>(slot))
        {
          continue;
        }
        orphen::ported::entity::FUN_00265ec0_destroy_entity(
            child, entityPool_, &sceneScript_.state().DAT_00343888_lights);
      }

      // FUN_002298d0 maps type 1 to 0 and everything else to non-zero, so only
      // Orphen reaches FUN_00251e40 -- which rebuilds the bandana the sweep
      // above just destroyed, on this slot. That is usually the lead, but after
      // opcode 0xB0 Orphen can be anywhere in the pool.
      if (entityPool_.slot(slot).typeId00 == 1)
      {
        const EntityModelBinding *leaderBinding =
            modelStore_.bindingForTypeId(entityPool_.slot(slot).effectiveTypeId());
        if (orphen::ported::entity::FUN_00251e40_attach_bandana(
                entityPool_, slot, descriptorTable_,
                leaderBinding != nullptr ? leaderBinding->model : nullptr))
        {
          DAT_0054ee00_bandana_ = orphen::ported::entity::BandanaState{};
          DAT_004a7e00_boneOverrides_[orphen::ported::entity::kBandanaSlot].reset();
        }
      }

      // FUN_0020dc48(entity, -1): all 42 bytes of +0x168 back to zero. The
      // override poses in the DAT_004a7e00 half are not touched -- the original
      // clears 0x168..0x191 and nothing else.
      orphen::ported::model::FUN_0020dc48_clear_bone(DAT_004a7e00_boneOverrides_[slot], -1);
    };

    return environment;
  }

  // FUN_0022a418:339-354, the scene environment block. Seeded into the
  // interpreter's own state rather than held separately, because the original
  // has exactly one set of globals here: FUN_0022a418 writes the defaults and
  // the scene script's opcodes overwrite the same words. Keeping one copy is
  // what makes "did the script set this?" a question we never have to ask.
  //
  //   0x35566c  light colour 1   0x606060 (FUN_0022a360 via DAT_00325390)
  //   0x355670  light colour 2   0xffffff
  //   0x355674  fog colour       0x505050
  //   0x355678  fog colour 2     0x505050
  //   0x35567c  fog near         drawDistance * 0.25
  //   0x355680  fog far          drawDistance
  //
  // The script reaches them through 0x96 (light 1), 0x97/0x98 (light 2 and its
  // direction), 0x99 (second direction), 0xB9/0xBA (fog colour) and 0xBB (fog
  // band). All eight are already implemented in the interpreter.
  void PortRuntime::seedSceneEnvironmentDefaults()
  {
    auto &state = sceneScript_.state();
    const float drawDistance = mapViewer_.drawDistance();

    // Seeded from the scene block that FUN_0022a418:185 has already applied, so
    // that a script 0xB8 overwrites a live value rather than a zero.
    state.DAT_0032538c_cameraDistance = drawDistance;
    state.uGpffffb6fc_globalRgb = 0x606060;
    state.uGpffffb700_vectorRgb = 0xFFFFFF;
    state.uGpffffb704_color1 = 0x505050;
    state.uGpffffb708_color2 = 0x505050;
    state.fGpffffb70c_fadeNear = drawDistance * 0.25f;
    state.fGpffffb710_fadeFar = drawDistance;
  }

  // Push whatever survived the script into the renderer: the fog band, and the
  // light block that FUN_00200e38:121-167 uploads to VU1 memory 0x2a0..0x2a7.
  // FUN_00254f60's item branch. The original builds the entity in place at
  // 0x0058C260 -- pool slot 2 -- and hangs it off the chest's role-1 bone.
  bool PortRuntime::buildChestItemEntity(std::size_t chestSlot, std::int16_t itemId)
  {
    constexpr std::size_t kItemSlot = 2;
    // FUN_00229c40(0x58c260, chest[+0x130] + 0x1F1). The 0x1F1 band shares one
    // descriptor and indexes its model record by the raw type id, so the item
    // id picks the model directly.
    const std::int32_t typeId = static_cast<std::int32_t>(itemId) + 0x1F1;

    auto &item = entityPool_.slot(kItemSlot);
    entityPool_.FUN_00229c40_initialize(kItemSlot, typeId, descriptorTable_);

    // The 0x1F1 band's meshes come out of ITM.BIN, which is not in every
    // extracted disc root. Say so rather than cross-fading to an empty box --
    // the caption still works, so the cutscene is not dropped for it.
    const EntityModelBinding *binding = modelStore_.bindingForTypeId(typeId);
    if (binding == nullptr || binding->model == nullptr)
    {
      std::cout << "[chest] item id " << itemId << " (type 0x" << std::hex << typeId << std::dec
                << ") has no model -- ITM.BIN missing from the disc root?\n";
    }

    orphen::ported::entity::FUN_00225bc8_set_animation(item, 4);

    auto &chest = entityPool_.slot(chestSlot);
    item.facingRadians5c = chest.facingRadians5c;
    // 0x4000 is the bit FUN_00239ce0:17 and FUN_00251ed8 both read as "do not
    // run this entity's behavior". Without it the item runs its *usable* handler
    // -- for a lantern that is FUN_002d4cd8, which lights the player and then
    // deletes itself.
    item.halfword04 = static_cast<std::uint16_t>(item.halfword04 | 0x4100);
    item.halfword08 = static_cast<std::uint16_t>(item.halfword08 | 0x0001);

    // FUN_0020dd78(chest, 1) then FUN_0020dc88: the item sits on the chest's
    // role-1 bone. Falling back to the chest's own origin keeps it in frame
    // when the palette is not built yet.
    orphen::ported::psm2::Vec3 anchor{chest.positionX20, chest.positionZ24, chest.positionY28};
    const auto &palette = DAT_00357e00_bonePalettes_[chestSlot];
    const EntityModelBinding *chestBinding = modelStore_.bindingForTypeId(chest.typeId00);
    if (chestBinding != nullptr && chestBinding->model != nullptr && !palette.empty())
    {
      const std::size_t bone =
          orphen::ported::model::FUN_0020dd78_bone_for_role(*chestBinding->model, 1);
      if (bone < palette.size())
      {
        const auto &matrix = palette[bone];
        anchor = {matrix[12], matrix[13], matrix[14]};
      }
    }
    item.positionX20 = anchor.x;
    item.positionZ24 = anchor.y;
    item.positionY28 = anchor.z;
    item.groundHeight4c = item.positionY28;

    // The ramp the cross-fade reads, and the level it starts at.
    item.fadeRamp62 = 0x60;
    item.fadeLevel134 = 3;
    return true;
  }

  // FUN_002342c0:39-47 and the half of FUN_00233eb8 that undoes it. The item
  // scene replaces the scene's own lighting and fog for as long as it is up.
  void PortRuntime::setItemSceneRenderState(bool enable)
  {
    itemSceneRenderState_ = enable;
    applySceneEnvironment();
  }

  void PortRuntime::applySceneEnvironment()
  {
    const auto &state = sceneScript_.state();

    // FUN_002342c0's block, in its own order:
    //   DAT_0035566c = 0x404040   the ambient
    //   DAT_00355670 = 0x808080   light 0's colour
    //   DAT_00355674 = 0          the fog colour
    //   DAT_003439c8 = (0, 0, -1) the light direction, straight down
    //
    // The fog colour is the one that shows. The global fade cap makes every
    // map primitive nearly transparent rather than nearly black, so what the
    // room reads as is whatever is behind it -- which is the fog-colour clear.
    constexpr std::uint32_t kItemSceneAmbient = 0x404040;
    constexpr std::uint32_t kItemSceneLight = 0x808080;
    constexpr std::uint32_t kItemSceneFog = 0x000000;

    // 0xB8 writes DAT_0032538c and fGpffffb6b8 = DAT_00355628 together, and
    // DAT_00355628 is what the visibility pass culls against -- so a script
    // that sets it mid-load moves the draw distance, not a camera parameter.
    // --draw-distance still wins over both the scene block and the script.
    if (!drawDistanceOverridden_ && state.DAT_0032538c_cameraDistance > 0.0f)
    {
      mapViewer_.setDrawDistance(state.DAT_0032538c_cameraDistance);
    }

    mapViewer_.setFogColour(itemSceneRenderState_ ? kItemSceneFog : state.uGpffffb708_color2);
    mapViewer_.setClearColour(itemSceneRenderState_ ? kItemSceneFog : state.uGpffffb704_color1);
    mapViewer_.setFogBand(state.fGpffffb70c_fadeNear, state.fGpffffb710_fadeFar);

    // FUN_00200e38:121-167 builds the two VIF unpacks that feed VU1's lighting:
    //
    //   0x6c0302a0  three quadwords, only .x set, from -DAT_003439c8/cc/d0
    //   0x6e0542a3  five quadwords of bytes -- uGpffffb700 into light 0's
    //               colour at 0x2a3, uGpffffb6fc into the ambient at 0x2a7,
    //               and zero into 0x2a4..0x2a6
    //
    // Only slot 0 ever gets a direction on this path, so slots 1..3 sit at zero
    // colour and contribute nothing regardless of their intensity.
    orphen::ported::render::SceneLighting lighting;
    orphen::ported::render::SceneLighting::unpack(
        itemSceneRenderState_ ? kItemSceneAmbient : state.uGpffffb6fc_globalRgb,
        lighting.ambient);
    orphen::ported::render::SceneLighting::unpack(
        itemSceneRenderState_ ? kItemSceneLight : state.uGpffffb700_vectorRgb,
        lighting.lightColour[0]);
    // The EE negates the vector on upload, so the microprogram's dot product is
    // against -D and this holds the already-negated form.
    lighting.lightDirection[0] =
        itemSceneRenderState_
            ? orphen::ported::psm2::Vec3{0.0f, 0.0f, 1.0f}
            : orphen::ported::psm2::Vec3{-state.DAT_003439c8_vector[0],
                                         -state.DAT_003439c8_vector[1],
                                         -state.DAT_003439c8_vector[2]};
    lighting.active = true;
    // VU1 0x0206 reads the specular pass's colour straight from 0x2a3, the same
    // quadword as light 0, so the sheen is always tinted by the scene's
    // directional light. The direction is filled in per frame by
    // setGleamDirection(), which needs the camera.
    orphen::ported::render::SceneLighting::unpack(state.uGpffffb700_vectorRgb,
                                                  lighting.gleamColour);
    lighting.gleamActive = true;

    // FUN_0020b430, which compacts the live slots of DAT_00343888 into the VU0
    // light list. Table order is preserved, so the entries from slots 0..2 --
    // the ones that reach VU1 as directional lights 1..3 -- are always a prefix.
    // The item scene replaces the scene's lighting wholesale, so it drops these
    // too.
    if (!itemSceneRenderState_ && !suppressPointLights_)
    {
      const auto &table = state.DAT_00343888_lights;
      for (std::uint32_t index = 0;
           index < orphen::ported::render::LightTable::kSlotCount &&
           lighting.pointLightCount < orphen::ported::render::SceneLighting::kPointLightCapacity;
           ++index)
      {
        const auto &source = table.slot(index);
        if (source.radius == 0.0f)
        {
          continue;
        }
        auto &light = lighting.pointLights[lighting.pointLightCount++];
        light.position = {source.x, source.y, source.z};
        light.radius = source.radius;
        light.radiusSquared = source.radius * source.radius;
        light.inverseRadiusSquared = 1.0f / light.radiusSquared;
        light.colour[0] = static_cast<float>(source.red) / 255.0f;
        light.colour[1] = static_cast<float>(source.green) / 255.0f;
        light.colour[2] = static_cast<float>(source.blue) / 255.0f;
        light.tableSlot = static_cast<int>(index);
        if (index < static_cast<std::uint32_t>(
                        orphen::ported::render::SceneLighting::kDirectionalTableSlots))
        {
          ++lighting.directionalPointLights;
        }
      }
    }
    // setSceneLighting replaces the block wholesale, so the toggles have to be
    // carried across or a scene change would silently turn them back off.
    lighting.applyLightFloor = mapViewer_.sceneLighting().applyLightFloor;
    lighting.applyEntityLightFloor = mapViewer_.sceneLighting().applyEntityLightFloor;
    lighting.applyUnlitFlag = mapViewer_.sceneLighting().applyUnlitFlag;
    mapViewer_.setSceneLighting(lighting);
  }

  // Everything a scene needs once its map is in place. Called from initialize
  // and again whenever MapViewer reports a new map generation, so loading the
  // first scene and cycling to another go through the same code -- the two
  // paths having diverged is what left cycled maps rendering the first scene's
  // fog, model bindings and entity set.
  // FUN_00228e28:150-193. Boot loads SCR.BIN resource 0xBD once and derives the
  // map-streamed prop banks from it; nothing per-scene about it, so this runs at
  // initialize rather than per scene load.
  void PortRuntime::loadMapPropDescriptors()
  {
    mapPropTable_.reset();
    if (discRoot_.empty())
    {
      return;
    }

    orphen::harness::FlatBinArchive scrArchive;
    if (!scrArchive.open(discRoot_ / "SCR.BIN"))
    {
      std::cout << "[props] SCR.BIN not found; map-streamed props unavailable\n";
      return;
    }

    constexpr std::uint32_t kDAT_00228e28_descriptorResource = 0xBD;
    const std::vector<std::uint8_t> blob = scrArchive.decode(kDAT_00228e28_descriptorResource);
    if (blob.empty() || !mapPropTable_.FUN_00228e28_build(blob))
    {
      std::cout << "[props] SCR.BIN resource 0xBD did not yield prop banks\n";
      return;
    }

    std::cout << "[props] SCR.BIN 0xBD " << blob.size() << " bytes -> "
              << mapPropTable_.bankCount() << " banks\n";
  }

  // FUN_0022a178. The map's own texture pages are not a private list -- they go
  // into the *global* texture slots 0..9, from a ten-entry table at
  // DAT_00325394, and every slot index in the game refers to that one array.
  // That is what makes a PSC3 subdraw able to name a map page (see
  // drawObjectModel's passTexture) and what makes a PSM2 material slot's type
  // byte a slot index rather than a page index.
  //
  // eeMemory.bin confirms both the table and the result for s01_e012:
  // DAT_00325394 = {0286, 0002, 02c8, 0253, 000d, 02c9, 000f} and
  // DAT_003429a8[0..6] holds the same ids in the same order.
  //
  // **The table is the scene script's, not the bundle's page order**, and the
  // two do not always line up. FUN_0025B600 copies it out of header word 6,
  // and a zero entry is skipped rather than ending the list. s05_e018's is
  // {0, 005e, 021d, 0059, 021b, 0218, 0060, 005d}: hardware puts tex_005e in
  // slot 1 and draws the floor from slot 2. Loading pages from slot 0 drew the
  // whole room one sheet over -- floor from the wall sheet, the platform
  // emblems from the gold trim.
  void PortRuntime::seedMapTextureSlotsFrom(const orphen::harness::McbSceneSelection &scene)
  {
    try
    {
      const auto resources = orphen::harness::SceneResourceProvider::loadFromDisc(discRoot_, scene);
      const auto *record = resources.findFirst(1);
      const auto script = std::make_unique<orphen::ported::script::SceneScript>();
      if (record == nullptr || !script->load(resources.decodeRecord(*record)) ||
          !script->textureSlotTable().has_value())
      {
        return;
      }
      for (std::size_t slot = 0; slot < kMapTextureSlotCount; ++slot)
      {
        if (const std::uint16_t resourceId = (*script->textureSlotTable())[slot]; resourceId != 0)
        {
          modelStore_.mutableTextureSlots().FUN_00210280_load_into_slot(static_cast<int>(slot),
                                                                        resourceId);
        }
      }
    }
    catch (const std::exception &error)
    {
      std::cout << "[scene] map texture slots not seeded from --from-scene: " << error.what() << '\n';
    }
  }

  void PortRuntime::FUN_0022a178_bind_map_textures()
  {
    const auto &pages = mapViewer_.loadedTexturePages();
    std::array<int, orphen::harness::MapViewer::kMapTextureSlotCount> pageForSlot{};
    const auto &table = sceneScript_.textureSlotTable();
    for (std::size_t slot = 0; slot < kMapTextureSlotCount; ++slot)
    {
      // A port-only fallback for a scene with no header word 6 block, where
      // the original would load nothing: keep the page order.
      const std::uint16_t resourceId =
          table.has_value() ? (*table)[slot]
                            : (slot < pages.size() ? pages[slot].resourceId : std::uint16_t{0});
      pageForSlot[slot] = -1;
      if (resourceId == 0)
      {
        continue;
      }
      modelStore_.mutableTextureSlots().FUN_00210280_load_into_slot(static_cast<int>(slot), resourceId);
      for (std::size_t page = 0; page < pages.size(); ++page)
      {
        if (pages[page].resourceId == resourceId)
        {
          pageForSlot[slot] = static_cast<int>(page);
          break;
        }
      }
    }
    mapViewer_.setMapTextureSlotPages(pageForSlot);
  }

  // FUN_002239c8:18-33, the top of the field frame:
  //
  //   if ((uGpffffb27c != 0) && (1 < iGpffffadbc - 9U) &&
  //      (((uGpffffb27c & 2) == 0 || (FUN_0025d238(0) != 0)))) {
  //     FUN_002f9308(0,0); FUN_00305110(); FUN_0022a418(); ...
  //   }
  //
  // `uGpffffb27c` is DAT_003551ec and `iGpffffadbc` is DAT_00354d2c, the game
  // mode -- gp 0xffffadbc against the 0x00359F70 base. The unsigned `1 < mode -
  // 9` excludes modes 9 and 10 and nothing else, and bit 1 of the request defers
  // the load until the fade-out block has bottomed out.
  //
  // Opcode 0x8E writes 0x20001, so neither gate defers it. The waiting is done
  // by the script instead: s01_e012's subproc 0x1187 spins on `0x86` -- the same
  // FUN_0025d238 -- before it ever reaches the 0x8E. Modelling the bit anyway
  // costs one branch and keeps the two readings of "the fade is done" from
  // drifting apart when a scene does set it.
  orphen::ported::battle::BattleUpdateEnvironment PortRuntime::battleUpdateEnvironment(
      std::uint16_t frameTicks)
  {
    orphen::ported::battle::BattleUpdateEnvironment environment;
    environment.party = &battleParty_;
    environment.pool = &entityPool_;
    environment.descriptors = &descriptorTable_;
    environment.trace = &battleTrace_;
    environment.paths = pathFollowers_.get();
    environment.frameTicks = frameTicks;
    environment.boneOverrides = DAT_004a7e00_boneOverrides_;
    environment.poseFilters = DAT_003ffe00_poseFilters_;
    environment.FUN_00267d38_play_at_entity = [this](std::uint16_t cue, std::size_t slot)
    {
      const auto &at = entityPool_.slot(slot);
      soundEngine_.FUN_00267d38_play_at(cue, at.positionX20, at.positionZ24, at.positionY28);
    };
    environment.FUN_00255d88_terrain_word = [this](std::size_t slot)
    {
      const auto *map = mapViewer_.loadedMap();
      return orphen::ported::entity::FUN_00255d88_terrain_word(
          entityPool_.slot(slot), map,
          [map](float x, float y, float z)
          {
            if (map == nullptr)
            {
              return std::int16_t{-1};
            }
            const auto sample = FUN_00227070_sample_ground(*map, x, y, z, 0.0f, 0.0f, 2u, 0u);
            return static_cast<std::int16_t>(sample.found ? sample.packedPrimitive : -1);
          });
    };
    environment.FUN_00216868_random = [this] { return FUN_00216868_random(); };
    environment.FUN_002d5630_damage_bar = [this](bool upperBank, std::int32_t hitPoints,
                                                 std::int32_t maxHitPoints, std::int32_t damage)
    {
      orphen::ported::entity::FUN_002d5630_arm_health_bar(entityPool_, upperBank, hitPoints,
                                                          maxHitPoints, damage,
                                                          DAT_003555d3_groupEScene_);
    };
    environment.FUN_00243d18_teardown = [this] { battleParty_.FUN_00243d18_teardown(battleEnvironment()); };
    // Class 5's spell states hang their effect off the caster's role-4 bone.
    environment.FUN_0020dd78_bone_for_role = [this](std::size_t slot, std::uint8_t role) -> std::size_t
    {
      if (slot >= entityPool_.slotCount())
      {
        return 0;
      }
      const EntityModelBinding *binding =
          modelStore_.bindingForTypeId(entityPool_.slot(slot).effectiveTypeId());
      if (binding == nullptr || binding->model == nullptr)
      {
        return 0;
      }
      return orphen::ported::model::FUN_0020dd78_bone_for_role(*binding->model, role);
    };

    // The spell voice. FUN_0024c058 walks DAT_0031da60 1 -> 2 -> 3 across the
    // charge, and the state handlers speak clip 0 on the charge and clip 1 on
    // the release. A VOICE.BIN entry for a spell is a *bank* -- a 0x40-byte
    // directory of clips -- not a single line, which is what FUN_00206aa0
    // caches and FUN_00206f08 indexes.
    environment.FUN_00206ae0_cache_voice = [this](std::uint32_t bankId, std::uint32_t channel) {
      if (channel >= 4)
      {
        return false;
      }
      DAT_00356480_voiceBankCache_[channel] = bankId;
      return true;
    };
    // Nothing streams asynchronously here: the bank is read straight off the
    // disc image, so a load is never in flight.
    environment.FUN_00206c28_voice_load_idle = [] { return true; };
    environment.FUN_00206a90_voice_busy = [this] { return FUN_00206a90_voice_busy(); };
    // FUN_00206CE0, as the battle pause does it: the original marks
    // DAT_00356788 0xFF and the IOP's key-off clears it; the port clears it at
    // once.
    environment.FUN_00206ce0_cut_voice = [this]
    {
      if (DAT_00356788_voiceHoldTicks_ != 0)
      {
        DAT_00356788_voiceHoldTicks_ = 0;
        soundEngine_.FUN_00206a48_stop_voice_line();
      }
    };
    environment.FUN_00206f08_play_voice = [this](std::uint32_t channel, std::uint32_t clipIndex)
    { return FUN_00206f08_play_voice_clip(channel, clipIndex); };
    return environment;
  }

  // FUN_00206F08 with FUN_00206D98's fallback: start the clip cached on a
  // channel. Shared by the battle module's spell lines (which name a clip inside
  // a multi-clip bank) and by script opcodes 0x135/0x136 (which want the whole
  // entry, i.e. clip 0).
  // FUN_00206A90: DAT_00356788, the one "a voice is speaking" byte. The port
  // keeps it in two places -- the bank-clip countdown here and the clip the
  // current dialogue record started -- so the answer is either.
  bool PortRuntime::FUN_00206a90_voice_busy() const
  {
    return DAT_00356788_voiceHoldTicks_ != 0 || dialogueStream_.ownClipPlaying();
  }

  bool PortRuntime::FUN_00206f08_play_voice_clip(std::uint32_t channel, std::uint32_t clipIndex)
  {
    if (channel >= std::size(DAT_00356480_voiceBankCache_))
    {
      return false;
    }
    // FUN_00206F08:10. Nothing starts while DAT_00356788 is up, whichever
    // voice raised it -- a cutscene record's own clip included.
    if (FUN_00206a90_voice_busy())
    {
      return false;
    }
    const std::uint32_t bankId = DAT_00356480_voiceBankCache_[channel];
    if (bankId == 0 || !voiceIndex_.valid())
    {
      return false;
    }
    const std::uint32_t hold = voiceIndex_.bankClipHoldTicks(bankId, clipIndex);
    if (hold == 0)
    {
      return false;
    }
    // Modelled as a countdown rather than a mixer query, so --frames output
    // does not depend on whether audio was enabled.
    DAT_00356788_voiceHoldTicks_ = hold;
    std::cout << "[voice] bank " << bankId << " clip " << clipIndex << " (" << hold << " ticks)"
              << std::endl;
    if (voiceAudioEnabled_ && voiceIndex_.hasAudio())
    {
      const std::vector<std::uint8_t> adpcm = voiceIndex_.readBankClipAdpcm(bankId, clipIndex);
      if (!adpcm.empty())
      {
        soundEngine_.FUN_00207010_play_voice_line(
            orphen::ported::sound::decodePsAdpcm(adpcm).samples,
            static_cast<float>(orphen::ported::sound::kVoiceSampleRate));
      }
    }
    return true;
  }

  // One --battle-report line per frame the player's action byte, state, charge
  // or cooldowns moved. Read-only: the trace cannot move a --frames run off its
  // deterministic path.

  // The harness's damage keys, 1..5 and 0.
  //
  // Nothing in the port lands a blow on the lead player: no ported enemy runs
  // an attack against it and the sword hit test only reads outward. So these
  // write FUN_00216140's four output fields directly -- +0xBE the damage, +0xBC
  // the reaction, +0xC0 its length in frames and +0xC4 the direction it came
  // from -- and FUN_00251ED8 spends them on its next frame exactly as it would
  // a real contact. The hit direction is the lead's own facing, so it turns
  // away from the blow the way a hit from in front would leave it.
  //
  //   1  a scratch, no reaction byte: FUN_00251ED8's ordinary stagger, 0x16
  //   2  a heavier one, same reaction
  //   3  +0xBC = 0x12, the knockback: state 0x18, flying then down then up
  //   4  +0xBC = 0x13, the flatten: state 0x17, squashed for 0x1E frames
  //   5  lethal, which takes the death branch and the gauge with it
  //   0  back to full hit points
  void PortRuntime::applyDebugDamageKeys(const InputSnapshot &input)
  {
    auto &lead = entityPool_.leadPlayer();

    if (input.debugHealRequested)
    {
      lead.staggerTimer12a = lead.maxHitPoints128;
      std::cout << "[debug] lead hp " << static_cast<int>(lead.staggerTimer12a) << '/'
                << static_cast<int>(lead.maxHitPoints128) << " (healed)" << std::endl;
      return;
    }

    if (input.debugDamageKind <= 0 || input.debugDamageKind > 5)
    {
      return;
    }

    struct DebugHitKind
    {
      const char *name;
      std::uint16_t damage;
      std::uint8_t reaction;    // entity +0xBC
      std::uint16_t frames;     // entity +0xC0
    };
    static constexpr DebugHitKind kDebugHitKinds[5] = {
        {"scratch", 3, 0x00, 0},
        {"hit", 12, 0x00, 0},
        {"knockback", 12, 0x12, 0x30},
        {"flatten", 12, 0x13, 0x1E},
        {"lethal", 0x3E7, 0x00, 0},
    };
    const DebugHitKind &kind = kDebugHitKinds[input.debugDamageKind - 1];

    leadPlayer_.FUN_00216140_stamp_hit(kind.damage, kind.reaction, kind.frames,
                                       lead.facingRadians5c);
    const std::int32_t before = static_cast<std::int16_t>(lead.staggerTimer12a);
    std::cout << "[debug] " << kind.name << " " << kind.damage << " -> lead hp " << before
              << '/' << static_cast<int>(lead.maxHitPoints128) << std::endl;
  }

  // --scenario. Harness input, not ported code: see harness/battle_scenario.h.
  // A set may only write a starting condition (hp, maxhp); everything after it
  // is the ported code's to decide.
  std::vector<int> PortRuntime::scenarioValues(const orphen::harness::ScenarioTarget &target,
                                               orphen::harness::ScenarioField field) const
  {
    using orphen::harness::ScenarioField;
    using orphen::harness::ScenarioTarget;
    using orphen::ported::entity::SlotStatus;
    std::vector<int> values;
    const auto read = [&](std::size_t slot) {
      const auto &entity = entityPool_.slot(slot);
      switch (field)
      {
      case ScenarioField::Hp:
        values.push_back(static_cast<std::int16_t>(entity.staggerTimer12a));
        return;
      case ScenarioField::MaxHp:
        values.push_back(static_cast<std::int16_t>(entity.maxHitPoints128));
        return;
      case ScenarioField::State:
        values.push_back(entity.state60 & 0xBFFF);
        return;
      case ScenarioField::Anim:
        values.push_back(static_cast<std::int16_t>(entity.animationA0));
        return;
      case ScenarioField::Action:
      {
        // Only an entity a party control block names has an action byte.
        using namespace orphen::ported::battle;
        for (std::uint32_t member = 0; member < kControlBlockCount; ++member)
        {
          const std::uint32_t control = BattleTables::controlBlock(member);
          if (battleParty_.entitySlotAt(control + control::kEntity08) == static_cast<std::int32_t>(slot))
          {
            values.push_back(battleParty_.tables().read<std::uint8_t>(control + control::kCurrentAction0f));
            return;
          }
        }
        return;
      }
      }
    };
    switch (target.kind)
    {
    case ScenarioTarget::Kind::Lead:
      read(0);
      break;
    case ScenarioTarget::Kind::Slot:
      if (target.value >= 0 && static_cast<std::size_t>(target.value) < entityPool_.slotCount() &&
          entityPool_.status(static_cast<std::size_t>(target.value)) != SlotStatus::Free)
      {
        read(static_cast<std::size_t>(target.value));
      }
      break;
    case ScenarioTarget::Kind::AnyOfType:
      for (std::size_t slot = 0; slot < entityPool_.slotCount(); ++slot)
      {
        if (entityPool_.status(slot) != SlotStatus::Free && entityPool_.slot(slot).typeId00 == target.value)
        {
          read(slot);
        }
      }
      break;
    }
    return values;
  }

  void PortRuntime::applyScenarioSets()
  {
    if (!scenario_.has_value())
    {
      return;
    }
    using orphen::harness::ScenarioField;
    for (const auto &set : scenario_->sets)
    {
      if (set.frame != frameCount_)
      {
        continue;
      }
      const std::size_t slot = set.target.kind == orphen::harness::ScenarioTarget::Kind::Lead
                                   ? 0
                                   : static_cast<std::size_t>(set.target.value);
      if (slot >= entityPool_.slotCount())
      {
        std::cout << "[scenario] line " << set.line << ": slot " << slot << " is out of range\n";
        continue;
      }
      auto &entity = entityPool_.slot(slot);
      if (set.field == ScenarioField::Hp)
      {
        entity.staggerTimer12a = static_cast<std::uint16_t>(set.value);
      }
      else if (set.field == ScenarioField::MaxHp)
      {
        entity.maxHitPoints128 = static_cast<std::uint16_t>(set.value);
      }
      std::cout << "[scenario] f=" << frameCount_ << " set slot " << slot << ' '
                << orphen::harness::scenarioFieldName(set.field) << " = " << set.value << '\n';
    }
  }

  void PortRuntime::checkScenarioExpectations()
  {
    if (!scenario_.has_value() || frameCount_ == 0 || scenarioCheckedFrame_ == frameCount_)
    {
      return;
    }
    scenarioCheckedFrame_ = frameCount_;
    const std::uint32_t frame = frameCount_;
    for (auto &expect : scenario_->expects)
    {
      if (frame < expect.first || frame > expect.last || expect.held || expect.broken)
      {
        continue;
      }
      ++expect.framesChecked;
      const std::vector<int> values = scenarioValues(expect.target, expect.field);
      // `expect` wants one matching entity on one frame; `expect-all` wants
      // every matching entity on every frame. For type:N, none present is a
      // pass for expect-all ("no 0x1C7 ever reads 3"); for lead or slot:N,
      // nothing to read is a failure either way.
      bool match = false;
      if (expect.everyFrame)
      {
        match = !values.empty() || expect.target.kind == orphen::harness::ScenarioTarget::Kind::AnyOfType;
        for (const int value : values)
        {
          if (!orphen::harness::scenarioCompare(value, expect.op, expect.value))
          {
            match = false;
            expect.seenValue = value;
            break;
          }
        }
      }
      else
      {
        for (const int value : values)
        {
          if (orphen::harness::scenarioCompare(value, expect.op, expect.value))
          {
            match = true;
            expect.seenValue = value;
            break;
          }
        }
        if (!match && !values.empty())
        {
          expect.seenValue = values.front();
        }
      }
      expect.sawValue = !values.empty();
      if (expect.everyFrame && !match)
      {
        expect.broken = true;
        expect.decidingFrame = frame;
      }
      else if (!expect.everyFrame && match)
      {
        expect.held = true;
        expect.decidingFrame = frame;
      }
    }
  }

  bool PortRuntime::finishScenario()
  {
    if (!scenario_.has_value())
    {
      return true;
    }
    checkScenarioExpectations();
    std::size_t passed = 0;
    for (const auto &expect : scenario_->expects)
    {
      // An expect-all passes only if the run covered its whole range.
      const bool covered = expect.framesChecked == expect.last - expect.first + 1;
      const bool pass = expect.everyFrame ? !expect.broken && covered : expect.held;
      passed += pass ? 1 : 0;
      const std::string seen = expect.sawValue ? "value " + std::to_string(expect.seenValue)
                                               : std::string("nothing to read");
      std::cout << "[scenario] " << (pass ? "PASS" : "FAIL") << " line " << expect.line << ": "
                << expect.text;
      if (pass && !expect.everyFrame)
      {
        std::cout << "  (frame " << expect.decidingFrame << ", " << seen << ')';
      }
      else if (!pass && expect.broken)
      {
        std::cout << "  (frame " << expect.decidingFrame << ", " << seen << ')';
      }
      else if (!pass && expect.everyFrame)
      {
        std::cout << "  (run ended after " << expect.framesChecked << " of its frames)";
      }
      else if (!pass)
      {
        std::cout << "  (" << expect.framesChecked << " frames checked, last " << seen << ')';
      }
      std::cout << '\n';
    }
    std::cout << "[scenario] " << scenario_->path << ": " << passed << '/' << scenario_->expects.size()
              << " passed\n";
    return passed == scenario_->expects.size();
  }

  void PortRuntime::sampleBattleTrace(std::uint32_t heldPad)
  {
    using namespace orphen::ported::battle;
    const std::int32_t member = battleParty_.DAT_00354ebe_playerSlot() - 1;
    if (member < 0 || member >= static_cast<std::int32_t>(kControlBlockCount))
    {
      return;
    }
    const std::uint32_t memberU = static_cast<std::uint32_t>(member);
    const std::uint32_t control = BattleTables::controlBlock(memberU);
    const auto &tables = battleParty_.tables();

    BattleTrace::Sample sample;
    sample.frame = frameCount_;
    sample.heldPad = heldPad;
    sample.pendingAction = tables.read<std::uint8_t>(control + control::kPendingAction0e);
    sample.currentAction = tables.read<std::uint8_t>(control + control::kCurrentAction0f);
    sample.target = tables.read<std::int16_t>(control + control::kTarget2c);
    sample.selectedSlot = battleParty_.selectedSlot(battleParty_.DAT_00354ebe_playerSlot());
    const std::int32_t entitySlot = battleParty_.entitySlotAt(control + control::kEntity08);
    if (entitySlot != kNoEntity)
    {
      const auto &actor = entityPool_.slot(static_cast<std::size_t>(entitySlot));
      sample.state = actor.state60;
      sample.animation = actor.animationA0;
      constexpr float kRadiansToDegreesLocal = 57.29578f;
      sample.facingDegrees =
          static_cast<std::int16_t>(actor.facingRadians5c * kRadiansToDegreesLocal);
      // FUN_002493B8 reads the halfword back through its own negate, so a
      // target state 106 has marked committed by negating still names a slot.
      const std::int32_t bearingSlot = sample.target < 0 ? -sample.target : sample.target;
      if (sample.target != -1 &&
          static_cast<std::size_t>(bearingSlot) < orphen::ported::entity::kEntitySlotCount)
      {
        const auto &body = entityPool_.slot(static_cast<std::size_t>(bearingSlot));
        sample.targetBearingDegrees = static_cast<std::int16_t>(
            std::atan2(body.positionZ24 - actor.positionZ24, body.positionX20 - actor.positionX20) *
            kRadiansToDegreesLocal);
      }
    }
    const std::int32_t bladeSlot =
        battleParty_.entitySlotAt(kDAT_0031da9c_attackEntity + memberU * 4);
    if (bladeSlot != kNoEntity)
    {
      sample.bladeLength = static_cast<std::uint16_t>(
          entityPool_.slot(static_cast<std::size_t>(bladeSlot)).scaleZ150 * 1000.0f);
    }
    const std::int32_t ringSlot = battleParty_.entitySlotAt(kDAT_0031da8c_slotEntity + memberU * 4);
    if (ringSlot != kNoEntity)
    {
      sample.ringScale = static_cast<std::uint16_t>(
          entityPool_.slot(static_cast<std::size_t>(ringSlot)).scale14c * 1000.0f);
    }
    const std::int32_t hitEffectSlot = battleParty_.DAT_0031dad0_sharedHitEffect();
    if (hitEffectSlot != kNoEntity &&
        static_cast<std::size_t>(hitEffectSlot) < orphen::ported::entity::kEntitySlotCount)
    {
      sample.hitEffectScale = static_cast<std::uint16_t>(
          entityPool_.slot(static_cast<std::size_t>(hitEffectSlot)).scale14c * 1000.0f);
    }
    // The charge is party record +0x3C, the accumulator FUN_00249128 fills and
    // FUN_00249270 divides by 0x780 to get the 0..4 level.
    sample.charge = tables.read<std::uint16_t>(BattleTables::partyRecord(memberU) + record::kChargeTimer3c);
    for (std::uint32_t index = 0; index < sample.cooldowns.size(); ++index)
    {
      sample.cooldowns[index] = tables.read<std::uint16_t>(BattleTables::cooldown(memberU, index));
    }
    battleTrace_.sample(sample);
  }

  orphen::ported::battle::BattleParty::Environment PortRuntime::battleEnvironment()
  {
    orphen::ported::battle::BattleParty::Environment environment;
    environment.pool = &entityPool_;
    environment.descriptors = &descriptorTable_;
    environment.encounter = &battleEncounter_;
    environment.items = &itemDatabase_;
    // The roster's +0x0A halfwords. FUN_002432d8 reads nothing else out of
    // DAT_00343688, so the rest of the record stays where the script layer
    // already keeps it.
    environment.DAT_00343692_partySlots = sceneScript_.state().DAT_00343692_partySlots;
    environment.DAT_00343688_partyRecords = sceneScript_.state().DAT_00343688_partyRecords;
    environment.partySlotCount = orphen::ported::script::SceneScriptState::kPartySlotCount;
    // FUN_0023C340's half of the battle: the ambient camera walks the
    // encounter's own spline pairs, and the target display interrupts it to
    // frame the enemy the D-pad picked.
    environment.camera = &fieldCamera_;
    environment.DAT_003551f8_sceneEntry = DAT_003551f8_groupEntry_;
    environment.DAT_00343878_frameFeedback = &DAT_00343878_frameFeedback_;
    // FUN_002334E8's four tables, and the glyph widths FUN_00238E68 measures
    // the two captions with.
    environment.stats = &characterStats_;
    environment.objectStats = &DAT_00354d64_objectStats_;
    environment.font = &dialogueFont_;
    // DAT_00355208: seeded by FUN_0022A418:50, then replaced by opcode 0x3C.
    environment.DAT_00355208_objectGroup = DAT_00355208_mapPropBank_;
    environment.FUN_00216868_random = [this] { return FUN_00216868_random(); };
    environment.FUN_0025d618_decode_waypoints =
        [this](std::uint32_t at, std::vector<orphen::ported::psm2::Vec3> &out) {
          return sceneScript_.FUN_0025d618_decode_waypoints(at, out);
        };
    return environment;
  }

  // FUN_002F1808, the numbered-movie player: everything that touches game
  // state, with the picture and sound handed to movieHost_. See
  // ported/movie/original_movie_session.h for the tables and the skip rule, and
  // harness/movie_player.h for the session loop.
  //
  // The chain is not decoration -- FUN_002F1808's do/while re-enters itself, so
  // one request can be several movies:
  //
  //     movie 2                     -> then movie 13
  //     movie 17, flag 0x55A clear  -> then movie 1, or movie 3 if 0x55B is set
  //
  // s14_e002's hand-off asks for 17, which is why the end of the chapter is two
  // films rather than one. The `section == 12` break is the original's: the
  // title screen is section 12, and a movie session that dropped back to it
  // stops the chain.
  //
  // Each leg sets its own DAT_00326FF8 flag before it plays, whether or not
  // anything is on screen, so a headless run leaves the same flags a windowed
  // one does. The skip lock is decided once, before the chain.
  //
  // Not ported: the work-buffer carve-up out of DAT_003557B8, the scratchpad
  // save and restore around the session, FUN_00222BE8 and the two
  // FUN_00200C48 calls, and the four gp words cleared on the way out. Two of
  // those are the pressed-pad words, which the port recomputes every poll.
  void PortRuntime::FUN_002f1808_play_movie(int movieId, bool musicFading)
  {
    namespace movie = orphen::ported::movie;
    auto &flags = sceneScript_.state();

    const bool skipLocked = movie::FUN_002f1808_skip_locked(
        movieId, DAT_00572c38_debugText_.DAT_003555da_debugActive(), DAT_0035558c_openingMovieShown_);

    // FUN_00206840 runs once per leg, inside FUN_002F2198; only the first owes
    // the fade its 60 vblanks, because the rest start long after.
    int holdVblanks = musicFading ? movie::kMusicFadeHoldVblanks : 0;

    for (;;)
    {
      if (movieId < 1 || movieId > movie::kMovieCount)
      {
        // The original indexes its tables with no bounds check.
        std::cout << "[movie] id " << movieId << " is outside M01..M19 -- not played\n";
        FUN_00206840_clear_music_for_movie();
        break;
      }

      flags.FUN_002663a0_setEventFlag(movie::DAT_00326ff8_movieFlag[movieId - 1]);

      MovieRequest request;
      request.movieId = movieId;
      request.path = discRoot_ / "MV3" / movie::movieFileName(movieId);
      request.volume = movie::DAT_00326fd0_movieVolume[movieId - 1];
      request.skipLocked = skipLocked;
      request.musicFadeHoldVblanks = holdVblanks;
      request.FUN_00206840_replace_music = [this] { FUN_00206840_clear_music_for_movie(); };
      holdVblanks = 0;

      if (movieHost_)
      {
        if (movieHost_(request) == MovieOutcome::QuitRequested)
        {
          movieQuitRequested_ = true;
          break;
        }
      }
      else
      {
        request.FUN_00206840_replace_music();
        std::cout << "[movie] " << movie::movieFileName(movieId) << " -- not played, no movie host (frame "
                  << frameCount_ << ")\n";
      }

      if (DAT_003551f4_sceneSection_ == 0xC)
      {
        break;
      }
      if (movieId == 2)
      {
        movieId = 13;
        continue;
      }
      if (movieId != 0x11 || flags.FUN_00266368_eventFlag(0x55A))
      {
        break;
      }
      movieId = flags.FUN_00266368_eventFlag(0x55B) ? 3 : 1;
    }
  }

  // FUN_00206680, as FUN_0022A418 reaches it just before a movie: the eight
  // requests at DAT_0031E678 have been zeroed, so every slot fails the "same
  // piece as before" test and takes LAB_0020676C's FUN_00206260(slot, 0xC, 0).
  // DAT_00354BCC then records the vblank it happened on, which is what
  // FUN_00206840 waits 60 vblanks past.
  bool PortRuntime::FUN_00206680_fade_music_for_movie()
  {
    if (DAT_003551f4_sceneSection_ == 0xC && DAT_003551f0_sceneEntry_ == 1)
    {
      return false;
    }
    for (std::size_t slot = 0; slot < orphen::ported::sound::kMusicSlotCount; ++slot)
    {
      soundEngine_.FUN_00206260_ramp_down_slot(slot, 0xC, 0);
    }
    return true;
  }

  // FUN_00206840 with every request zero. The first slot whose shadow in
  // DAT_00356A18 is not already zero gets FUN_00205938(slot, 0, 0) -- record 0
  // loaded and left stopped -- and the loop then zeroes every later shadow,
  // because FUN_00205938 tears down the banks from that slot upward. The
  // port's load replaces one slot only, so the later ones are stopped by hand.
  void PortRuntime::FUN_00206840_clear_music_for_movie()
  {
    if (DAT_003551f4_sceneSection_ == 0xC && DAT_003551f0_sceneEntry_ == 1)
    {
      return;
    }
    for (std::size_t slot = 0; slot < orphen::ported::sound::kMusicSlotCount; ++slot)
    {
      if (soundEngine_.slotRequestIndex(slot) == 0)
      {
        continue;
      }
      FUN_00205938_load_music_slot(slot, 0, false);
      for (std::size_t later = slot + 1; later < orphen::ported::sound::kMusicSlotCount; ++later)
      {
        soundEngine_.FUN_00205f40_stop_slot(later);
      }
      break;
    }
    // FUN_00206840's closing copy of the requests over the shadow.
    for (std::size_t slot = 0; slot < orphen::ported::sound::kMusicSlotCount; ++slot)
    {
      soundEngine_.setSlotRequestIndex(slot, 0);
    }
  }

  void PortRuntime::FUN_002239c8_service_scene_change(std::uint32_t frameTicks)
  {
    if (DAT_003551ec_sceneRequest_ == 0)
    {
      return;
    }
    if (DAT_00354d2c_gameMode_ - 9u <= 1u)
    {
      return;
    }
    // FUN_002239C8:29. Bit 1 of the request means "hold the scene until the
    // fade-out block reports done", and FUN_0025D238 steps that block on
    // DAT_003555BC -- the frame's own tick. The port used to hand it a literal
    // zero, so the level never climbed and a request carrying bit 1 waited for
    // ever. Nothing set that bit before module 12's START did.
    if ((DAT_003551ec_sceneRequest_ & 2u) != 0 &&
        !DAT_00571dc0_screenFade_.FUN_0025d238_step_fade_out(frameTicks))
    {
      return;
    }

    // FUN_0022a418:42-48. Flag 0x500 is the title menu's New Game: the leader
    // goes back to Orphen (type 1), FUN_002294D0 wipes the run, and the field
    // camera takes FUN_00216930's defaults -- which the port's load installs
    // anyway. DAT_003555D3 is cleared here and recomputed on the next line.
    if (sceneScript_.state().FUN_00266368_eventFlag(orphen::ported::scene::kNewGameFlag))
    {
      entityPool_.leadPlayer().typeId00 = 1;
      FUN_002294d0_new_game_reset();
      fieldCamera_.FUN_00216930_install_normal_field_defaults();
    }

    // FUN_0022a418:49. Sticky for as long as the scene stays loaded, because
    // FUN_0022a238 keeps reading it to pick a descriptor list.
    DAT_003555d3_groupEScene_ = (DAT_003551ec_sceneRequest_ & 0x20000u) != 0;

    // FUN_0022a418:58-63. A load of s12_e010 with no movie queued plays movie
    // 0x12 first -- unless it comes from s12_e040/e041, or the debug byte has
    // bit 2 without bit 8 (retail boots it at 0x22, so never here). The title
    // screen's own way back from gameplay, FUN_00237A08, queues -1 to get past
    // this.
    if (DAT_003555d2_movieRequest_ == 0 &&
        DAT_003551f4_sceneSection_ == orphen::ported::scene::kTitleSceneSection &&
        DAT_003551f0_sceneEntry_ == orphen::ported::scene::kTitleSceneEntry &&
        !DAT_003555d3_groupEScene_ &&
        (DAT_00354d78_previousSection_ != orphen::ported::scene::kTitleSceneSection ||
         static_cast<unsigned>(DAT_00354d7c_previousEntry_ - 0x28) > 1u))
    {
      DAT_003555d2_movieRequest_ = 0x12;
      sceneScript_.state().FUN_002663d8_clearEventFlag(
          orphen::ported::scene::kReturnedFromGameFlag);
    }

    // FUN_0022a418:64-72, and note where it sits: **between** the group-0xE
    // decision and the load. The movie plays over the fade the request already
    // brought down, and the next scene is loaded behind it.
    //
    // The eight halfwords it zeroes, walking down from DAT_0031E686, are the
    // scene's music requests, so FUN_00206680 then fades every slot out; the
    // port has no copy of that array and passes the zeros implicitly. Not
    // ported: FUN_00203AA0(4), a display-mode swap for the MPEG decoder, and
    // FUN_0022A1F8, which clears the ten-halfword tables at DAT_00325350 and
    // DAT_00325394 that nothing in the port models yet. The unconditional
    // `DAT_003555d2 = 0` on the line after is kept.
    if (DAT_003555d2_movieRequest_ > 0)
    {
      const bool musicFading = FUN_00206680_fade_music_for_movie();
      FUN_002f1808_play_movie(DAT_003555d2_movieRequest_, musicFading);
    }
    DAT_003555d2_movieRequest_ = 0;

    // FUN_0022a418:77-96, uVar17: whether the island map goes up on the way.
    uVar17_islandMapDetour_ = orphen::ported::scene::FUN_0022a418_shows_island_map(
        DAT_00354d70_islandAreas_, DAT_003551ec_sceneRequest_,
        sceneScript_.state().FUN_00266368_eventFlag(orphen::ported::scene::kIslandMapOptionFlag),
        DAT_003551f4_sceneSection_, DAT_003551f0_sceneEntry_, DAT_00354d78_previousSection_,
        DAT_00354d7c_previousEntry_);

    // FUN_0022a418:98-103. Two calls, one selector each: the ordinary scene
    // takes (DAT_003551f4, DAT_003551f0) and the group-0xE scene takes
    // (0xE, DAT_003551f8).
    const orphen::harness::McbSceneSelection destination{
        static_cast<std::uint16_t>(DAT_003555d3_groupEScene_ ? kGroupEScene : DAT_003551f4_sceneSection_),
        static_cast<std::uint16_t>(DAT_003555d3_groupEScene_ ? DAT_003551f8_groupEntry_ : DAT_003551f0_sceneEntry_)};

    if (discRoot_.empty())
    {
      std::cout << "[scene] change to " << orphen::harness::sceneName(destination)
                << " ignored: no disc root to load it from\n";
      DAT_003551ec_sceneRequest_ = 0;
      DAT_003555d3_groupEScene_ = false;
      return;
    }

    std::cout << "[scene] " << (mapViewer_.loadedDiscScene().has_value()
                                    ? orphen::harness::sceneName(*mapViewer_.loadedDiscScene())
                                    : std::string("<none>"))
              << " -> " << orphen::harness::sceneName(destination) << " (request 0x" << std::hex
              << DAT_003551ec_sceneRequest_ << std::dec << ", frame " << frameCount_ << ")\n";

    try
    {
      mapViewer_.loadDiscSceneMap(discRoot_, destination);
    }
    catch (const std::exception &error)
    {
      // The original walks off the end of the table into FUN_0026c088 and stops
      // the machine. Staying on the scene that is already loaded is the more
      // useful failure here, and clearing the request stops it retrying every
      // frame.
      std::cerr << "[scene] " << orphen::harness::sceneName(destination)
                << " could not be loaded: " << error.what() << '\n';
      uVar17_islandMapDetour_ = false;
      DAT_003551ec_sceneRequest_ = 0;
      DAT_003555d3_groupEScene_ = false;
      return;
    }

    // FUN_0022a418:113-124, ahead of the script load at :130. **Flags 0..1023
    // -- MFLG and BFLG, the first 0x80 bytes of DAT_00342B70 -- are per-map**,
    // and a genuine map change zeroes them. Only SFLG/TFLG (1024 up) are
    // game-wide. The exceptions are the ones that need the flags to survive:
    // a reload of the same scene, the island map s12_e001 in either
    // direction (0x8EF records "arrived from it"), and a request carrying bit
    // 0x20000 or 0x80000 -- which is how s14_e001's BFLG 58 reaches s14_e031.
    //
    // Without it s01_e012's flag 300 survived all the way to s05_e051, whose
    // wake-up subprocess only runs while 300 is clear: it parked, and the
    // party stayed at the fade level 3 its init had set them to.
    //
    // DAT_003551f4/f0 name the destination here. A group-0xE load leaves them on
    // the departing scene, but it always carries 0x20000 and so never clears.
    {
      constexpr std::uint32_t kFromIslandMapFlag = 0x8EF;
      constexpr std::uint32_t kFlag508 = 0x508;
      constexpr std::size_t kPerMapFlagBytes = 0x80;
      constexpr int kIslandSection = 0xC;
      constexpr int kIslandEntry = 1;
      auto &flags = sceneScript_.state();
      if (DAT_00354d7c_previousEntry_ == kIslandEntry &&
          DAT_00354d78_previousSection_ == kIslandSection)
      {
        flags.FUN_002663a0_setEventFlag(kFromIslandMapFlag);
      }
      else
      {
        flags.FUN_002663d8_clearEventFlag(kFromIslandMapFlag);
      }
      flags.FUN_002663d8_clearEventFlag(kFlag508);
      const bool sceneChanged = DAT_00354d7c_previousEntry_ != DAT_003551f0_sceneEntry_ ||
                                DAT_00354d78_previousSection_ != DAT_003551f4_sceneSection_;
      const bool toIslandMap = DAT_003551f0_sceneEntry_ == kIslandEntry &&
                                   DAT_003551f4_sceneSection_ == kIslandSection;
      if (sceneChanged && !toIslandMap &&
          !flags.FUN_00266368_eventFlag(kFromIslandMapFlag) &&
          (DAT_003551ec_sceneRequest_ & 0xA0000u) == 0)
      {
        std::fill_n(std::begin(flags.DAT_00342b70_flags), kPerMapFlagBytes, std::uint8_t{0});
      }
    }

    // FUN_0022a418's body. The port's share of it is loadSceneForCurrentMap,
    // which reads DAT_003555d3 and DAT_003551f4 as they stand now.
    loadSceneForCurrentMap();

    // FUN_0022a418:409-411. The scene that was current becomes the previous
    // one, and the request is spent. Note the ordering: 0x8E left
    // DAT_003551f4/f0 naming the *departing* scene, and that is deliberately
    // what gets recorded -- a group-0xE scene has no coordinates of its own in
    // that pair.
    DAT_00354d7c_previousEntry_ = DAT_003551f0_sceneEntry_;
    DAT_00354d78_previousSection_ = DAT_003551f4_sceneSection_;
    DAT_003551ec_sceneRequest_ = 0;

    // FUN_0022a418:416-425. The destination is in place but none of its script
    // has run. Keep what it was given, load the island map over it, and let the
    // map's exit load it again for real.
    if (uVar17_islandMapDetour_)
    {
      uVar17_islandMapDetour_ = false;
      FUN_00266fc0_snapshot_for_island_map();
      DAT_00354d80_backupSection_ = DAT_003551f4_sceneSection_;
      DAT_00354d84_backupEntry_ = DAT_003551f0_sceneEntry_;
      DAT_003551f4_sceneSection_ = orphen::ported::scene::kIslandMapSection;
      DAT_003551f0_sceneEntry_ = orphen::ported::scene::kIslandMapEntry;
      DAT_003551ec_sceneRequest_ = orphen::ported::scene::kIslandMapRequest;
      FUN_002239c8_service_scene_change(frameTicks);
    }
  }

  void PortRuntime::FUN_00228e28_load_island_areas()
  {
    DAT_00354d70_islandAreas_.clear();
    orphen::harness::FlatBinArchive maps;
    if (discRoot_.empty() || !maps.open(discRoot_ / "MAP.BIN"))
    {
      return;
    }
    try
    {
      DAT_00354d70_islandAreas_ =
          orphen::ported::psm2::loadDecodedPsm2(
              maps.decode(orphen::ported::scene::kIslandMapResource))
              .DAT_003556e8_objectPlacements;
    }
    catch (const std::exception &error)
    {
      std::cerr << "[island map] MAP.BIN record 0x6C did not parse (" << error.what()
                << "); the map will not show between areas\n";
    }
    // The original copies 0x400 bytes, 0x40 records.
    if (DAT_00354d70_islandAreas_.size() > 0x40)
    {
      DAT_00354d70_islandAreas_.resize(0x40);
    }
  }

  // FUN_00266FC0 fills the save block. The port keeps the parts the island map
  // would otherwise overwrite; inventory, loadout and party are not touched by
  // it.
  void PortRuntime::FUN_00266fc0_snapshot_for_island_map()
  {
    const auto &lead = entityPool_.leadPlayer();
    const auto &state = sceneScript_.state();
    IslandMapSnapshot snapshot;
    std::copy(std::begin(state.DAT_00342b70_flags), std::end(state.DAT_00342b70_flags),
              snapshot.DAT_00342b70_flags.begin());
    snapshot.DAT_003551f4_section = DAT_003551f4_sceneSection_;
    snapshot.DAT_003551f0_entry = DAT_003551f0_sceneEntry_;
    snapshot.DAT_00354d80_backupSection = DAT_00354d80_backupSection_;
    snapshot.DAT_00354d84_backupEntry = DAT_00354d84_backupEntry_;
    snapshot.DAT_0058beb0_leader = lead.typeId00;
    snapshot.DAT_0058bf0c_facing = lead.facingRadians5c;
    snapshot.DAT_0058bed0_position = {lead.positionX20, lead.positionZ24, lead.positionY28};
    DAT_00355050_islandSnapshot_ = snapshot;
  }

  void PortRuntime::FUN_00266e50_restore_after_island_map()
  {
    if (!DAT_00355050_islandSnapshot_.has_value())
    {
      return;
    }
    const IslandMapSnapshot &snapshot = *DAT_00355050_islandSnapshot_;
    std::copy(snapshot.DAT_00342b70_flags.begin(), snapshot.DAT_00342b70_flags.end(),
              std::begin(sceneScript_.state().DAT_00342b70_flags));
    DAT_003551f4_sceneSection_ = snapshot.DAT_003551f4_section;
    DAT_003551f0_sceneEntry_ = snapshot.DAT_003551f0_entry;
    DAT_00354d80_backupSection_ = snapshot.DAT_00354d80_backupSection;
    DAT_00354d84_backupEntry_ = snapshot.DAT_00354d84_backupEntry;
    auto &lead = entityPool_.leadPlayer();
    lead.typeId00 = snapshot.DAT_0058beb0_leader;
    lead.facingRadians5c = snapshot.DAT_0058bf0c_facing;
    lead.positionX20 = snapshot.DAT_0058bed0_position.x;
    lead.positionZ24 = snapshot.DAT_0058bed0_position.y;
    lead.positionY28 = snapshot.DAT_0058bed0_position.z;
    DAT_00325340_requestedSpawn_ = snapshot.DAT_0058bed0_position;
    requestedSpawnFromSceneDefaults_ = false;
    DAT_00355050_islandSnapshot_.reset();
  }

  // 0x00272110, scene module 2. Modes 0, 3 and 4 are all it has.
  void PortRuntime::FUN_00272110_island_map_module(int mode, std::uint32_t frameTicks)
  {
    namespace scene = orphen::ported::scene;
    auto &marker = entityPool_.slot(scene::kIslandMarkerSlot);
    if (mode == 0)
    {
      islandMap_.reset();
      entityPool_.FUN_00229c40_initialize(scene::kIslandMarkerSlot, scene::kIslandMarkerType,
                                          descriptorTable_);
      marker.halfword04 =
          static_cast<std::uint16_t>(marker.halfword04 | scene::kIslandMarkerFlags04);
      marker.halfword08 =
          static_cast<std::uint16_t>(marker.halfword08 | scene::kIslandMarkerFlags08);
      marker.animationA0 = scene::kIslandMarkerAnimation;
      marker.depthBias133 = scene::kIslandMarkerDepthBias;
      marker.groundHeight4c = marker.positionY28;
      orphen::ported::entity::FUN_00229ef0_set_scale(marker, scene::kIslandMarkerScale,
                                                     &descriptorTable_);
      DAT_00355054_letterbox_.reset();
    }
    else if (mode == 3)
    {
      // DAT_00354D80/84 name the destination here, not a departure.
      const auto *area = scene::FUN_002727d8_area(
          DAT_00354d70_islandAreas_, DAT_00354d80_backupSection_, DAT_00354d84_backupEntry_);
      islandMapName_ = itemDatabase_.FUN_00272110_locationName(DAT_00354d80_backupSection_,
                                                               DAT_00354d84_backupEntry_);
      if (area != nullptr && !islandMapName_.empty())
      {
        marker.positionX20 = area->position.x;
        marker.positionZ24 = area->position.y;
        marker.positionY28 = area->position.z;
        marker.groundHeight4c = area->position.z;
      }
      else
      {
        islandMapName_ = FUN_0025b9e8_text(scene::kIslandNoNameMessage);
      }

      auto &lights = sceneScript_.state().DAT_00343888_lights;
      const std::int32_t slot = lights.FUN_00266008_allocateFromThree();
      marker.lightSlot195 = static_cast<std::int8_t>(slot);
      if (slot > 0)
      {
        auto &light = lights.slot(static_cast<std::uint32_t>(slot));
        light.x = marker.positionX20;
        light.y = marker.positionZ24;
        light.z = marker.positionY28 + scene::kIslandMarkerLightLift;
        light.red = 0xFF;
        light.green = 0xFF;
        light.blue = 0xFF;
        light.alpha = 1;
        light.radius = scene::kIslandMarkerLightRadius;
        lights.noteRadius(static_cast<std::uint32_t>(slot), light.radius);
      }

      auto &lead = entityPool_.leadPlayer();
      lead.halfword08 = static_cast<std::uint16_t>(lead.halfword08 | scene::kIslandLeadFlags08);
      lead.halfword04 = static_cast<std::uint16_t>(lead.halfword04 | scene::kIslandLeadFlags04);
      std::cout << "[island map] " << islandMapName_ << '\n';
    }
    else if (mode == 4)
    {
      islandMapTextDrawn_ = false;
      switch (islandMap_.state())
      {
      case scene::IslandMap::State::Open:
        islandMap_.open({marker.positionX20, marker.positionZ24, marker.positionY28});
        fieldCamera_.FUN_00217e18_release_manual_camera(false);
        fieldCamera_.FUN_00217d70_set_manual_camera(islandMap_.eye(), islandMap_.lookAt());
        break;
      case scene::IslandMap::State::Viewing:
        if (islandMap_.step(islandMapPad_, frameTicks))
        {
          // FUN_002256B0.
          soundEngine_.FUN_00267d38_play_flat(2);
          DAT_00571dc0_screenFade_.FUN_0025d1c0_arm(true, scene::kIslandExitFadeSpeed, 0);
        }
        fieldCamera_.FUN_00217d40_set_eye(islandMap_.eye());
        islandMapTextDrawn_ = true;
        break;
      case scene::IslandMap::State::Leaving:
        if (DAT_00571dc0_screenFade_.FUN_0025d238_step_fade_out(frameTicks))
        {
          if (DAT_00355050_islandSnapshot_.has_value())
          {
            FUN_00266e50_restore_after_island_map();
            DAT_003551ec_sceneRequest_ = scene::kIslandMapExitRequest;
          }
          else
          {
            std::cout << "[island map] loaded on its own, so there is nowhere to go on to\n";
          }
          islandMap_.setState(scene::IslandMap::State::Left);
        }
        break;
      case scene::IslandMap::State::Left:
        break;
      }
    }
  }

  // DAT_00355208's two readers in the port: FUN_00229980's streamed branch,
  // which the descriptor table owns, and the model binding that follows it.
  void PortRuntime::applyMapPropBank(int bank)
  {
    DAT_00355208_mapPropBank_ = bank;
    modelStore_.setMapPropTable(&mapPropTable_, bank);
    // The same banks reach the descriptor path, which is what lets a streamed
    // type id spawn from a real descriptor instead of struct defaults. Must be
    // before the script runs: the scene bootstrap spawns props immediately.
    descriptorTable_.setMapPropTable(&mapPropTable_, bank);
  }

  // `(*DAT_0032536c)(mode)` -- **the scene module**. FUN_0022A360 reads the
  // loaded scene's descriptor at load and takes its +0x02 as an index into
  // PTR_LAB_003252B8, a table of twenty-eight per-scene hooks; FUN_0022A418,
  // FUN_002239C8, FUN_00224640, FUN_00252828 and FUN_00265EC0 then call the
  // chosen one with a mode number, 0 through 9.
  //
  // Every module a **section-14** scene names opens the same way:
  //
  //     case 1:  FUN_00267E78(0x3253C0, 400);  FUN_00247F18(0x3253C0, 0x14);
  //
  // which is what puts the whole battle section into DAT_00354EC0's marker
  // targeting -- live cursors on everything, no pause, no pentagon. The port
  // had no module dispatch at all, so every battle ran the field encounter's
  // paused display instead, and a boss with no actor records of its own -- the
  // crab's hundred type 0x7E -- could not be aimed at.
  //
  // s14_e001 takes module **10**, FUN_0026C0F0, whose only other mode is 4:
  // two rewrites of the control block's pending action byte that keep the
  // player out of the walk-home state for the length of the fight.
  // `(*DAT_0032536c)(mode)` -- **the scene module**. FUN_0022A360 reads the
  // loaded scene's descriptor at load and takes its +0x02 as an index into
  // PTR_LAB_003252B8, a table of twenty-eight per-scene hooks; FUN_0022A418,
  // FUN_002239C8, FUN_00224640, FUN_00252828 and FUN_00265EC0 then call the
  // chosen one with a mode number, 0 through 9. The port reaches two of those
  // ten call sites: the load pair (0 and 1) and the per-frame one (4).
  //
  // It matters because ten of the modules install DAT_00354EC0's marker
  // targeting from their load hook, and the port had no dispatch at all -- so
  // every battle ran the field encounter's pause-and-pick display, and a boss
  // whose enemies have no actor records of their own could not be aimed at.
  // FUN_0022DC68(selector, enable, 0x800):
  //
  //   for each primitive: if (rec78 +0x04 & selector) rec78 +0x00 |= / &= ~bits;
  //
  // **Not the same array as FUN_0022DBC8**, which selects on the same word but
  // writes record80 +0x70 -- the draw-side copy of the same flags. One hides a
  // surface, the other stops it being ground; s14_e001 uses both, on different
  // groups, and reading them as one call makes the pier either invisible or
  // still solid.
  //
  // 0x800 is the bit both loops of FUN_00227840 require before a primitive is
  // offered to the overlap test at all, so clearing it removes the surface from
  // the ground scan outright.
  void PortRuntime::FUN_0022dc68_enable_map_terrain(std::uint32_t groupMask, bool solid)
  {
    auto *map = mapViewer_.loadedMap();
    if (map == nullptr)
    {
      return;
    }
    for (auto &record78 : map->DAT_003556b0_dRecords78)
    {
      if ((record78.terrainFlags & groupMask) == 0)
      {
        continue;
      }
      record78.leadingWord = solid ? (record78.leadingWord | 0x800u)
                                   : (record78.leadingWord & ~0x800u);
    }
  }

  void PortRuntime::FUN_0032536c_scene_module(int mode, std::uint32_t frameTicks)
  {
    if (DAT_0032536c_sceneModule_ < 0)
    {
      return;
    }
    using namespace orphen::ported::battle;

    // The ten of the twenty-eight modules whose load hook installs the marker
    // table. All ten spell it the same way --
    //
    //     FUN_00267E78(0x3253C0, 400);  FUN_00247F18(0x3253C0, 0x14);
    //
    // -- and **module 21 does it on mode 0 where the other nine do it on mode
    // 1**, which is the only difference between them.
    //
    //   4 FUN_0026C468   6 FUN_0026C600  10 FUN_0026C0F0  11 FUN_0026C568
    //  14 FUN_0026C1A0  15 FUN_0026C870  16 FUN_0026C4E8  19 FUN_0026C7F0
    //  20 FUN_0026C900  21 FUN_0026CAD0
    //
    // Not every section-14 scene is one of them: s14_e001 is module 10, but
    // rows 3, 4 and 15 of the section's descriptor list take modules 5, 3 and
    // 3, which do other things entirely and leave the battle in the field
    // encounter's paused targeting.
    const bool installsMarkers =
        DAT_0032536c_sceneModule_ == 4 || DAT_0032536c_sceneModule_ == 6 ||
        DAT_0032536c_sceneModule_ == 10 || DAT_0032536c_sceneModule_ == 11 ||
        DAT_0032536c_sceneModule_ == 14 || DAT_0032536c_sceneModule_ == 15 ||
        DAT_0032536c_sceneModule_ == 16 || DAT_0032536c_sceneModule_ == 19 ||
        DAT_0032536c_sceneModule_ == 20 || DAT_0032536c_sceneModule_ == 21;
    const int installMode = DAT_0032536c_sceneModule_ == 21 ? 0 : 1;
    if (installsMarkers && mode == installMode)
    {
      battleParty_.markers().FUN_00267e78_clear();
      battleParty_.markers().FUN_00247f18_register(static_cast<std::int16_t>(kMarkerCount));
    }

    // Mode 2, FUN_0022A418:187, under the same `uVar17 == 0` as modes 0 and 1.
    // Module 5, FUN_0026C228, is the one that does anything with it that the
    // port can see: it overrides the prop bank FUN_0022A418:50 seeded with
    // bank 5, whatever stage the battle was entered from. s14_e003 is module
    // 5, and without this its streamed props came out of no bank at all --
    // struct-default bodies and no +0x02/+0x04 flags, against hardware's
    // 0x80/0xD8 -- which left its two lanterns at a 0.15 radius.
    //
    // The module's other two modes are not ported: mode 1 is FUN_00205938(1,
    // 1, 1), a sound-bank load, and mode 4 latches DAT_00355214 once work
    // word 1 reaches 0x16, which nothing outside the module reads.
    if (mode == 2 && DAT_0032536c_sceneModule_ == 5)
    {
      applyMapPropBank(5);
      return;
    }

    if (DAT_0032536c_sceneModule_ == orphen::ported::scene::kIslandMapModule)
    {
      FUN_00272110_island_map_module(mode, frameTicks);
      return;
    }

    // Mode 3, FUN_0022A418:369 -- after the init entry and immediately before
    // the start entry. **Module 12, the title screen, is the only one the port
    // reaches it for**; see ported/scene/title_screen.h for what the mode
    // builds and why the logo is an entity rather than an overlay.
    if (mode == 3 && DAT_0032536c_sceneModule_ == orphen::ported::scene::kTitleSceneModule)
    {
      namespace title = orphen::ported::scene;
      auto &state = sceneScript_.state();

      // `*(int *)(DAT_00355060 + 4)`. Work word 1, which s12_e010's init entry
      // fills with the pool slot of the kneeling actor -- 10 in this scene.
      // Every position the shot is built from is that entity's, not the lead's.
      const std::uint32_t subject = state.DAT_00355060_work[1];
      if (subject >= entityPool_.slotCount())
      {
        return;
      }
      const auto &actor = entityPool_.slot(static_cast<std::size_t>(subject));

      // FUN_00271220:23-33. FUN_00305130 is cosf and FUN_00305218 is sinf, and
      // the radius/pitch pair is the ordinary field follow geometry
      // FUN_00216930 seeded -- 3.0 and 0.36651909.
      const float angle = DAT_0058c04c_titleOrbitAngle_;
      const float radius = fieldCamera_.followDistance();
      const float pitch = fieldCamera_.followPitch();
      const orphen::ported::psm2::Vec3 eye{actor.positionX20 - radius * std::cos(angle),
                                           actor.positionZ24 - radius * std::sin(angle),
                                           actor.positionY28 + radius * std::sin(pitch)};
      // The look-at is set once, here, and never moved again: FUN_00272010
      // only calls FUN_00217D40. `+0x4C + 0x58` is the sampled ground height
      // plus the collision height, so the shot points at the actor's head.
      const orphen::ported::psm2::Vec3 lookAt{actor.positionX20, actor.positionZ24,
                                              actor.groundHeight4c + actor.height58};
      fieldCamera_.FUN_00217e18_release_manual_camera(false);
      fieldCamera_.FUN_00217d70_set_manual_camera(eye, lookAt);

      // FUN_00271220:34-36, with FUN_00216690 the (-pi, pi] wrap. The actor
      // faces directly away from the camera, which is what keeps his back to
      // the player for the whole orbit.
      entityPool_.slot(static_cast<std::size_t>(subject)).facingRadians5c =
          orphen::ported::model::FUN_00216690_wrap_angle(fieldCamera_.yawRadians() +
                                                         title::kFacingBias);

      DAT_00342b7d_titleState_ = 0;
      DAT_0058c048_titleIdleTicks_ = 0;
      titleScreenActive_ = true;

      // FUN_00271220:41. Flag 0x511 is "the player has already been in the
      // game", and on that path the module puts no logo up at all.
      if (state.FUN_00266368_eventFlag(title::kReturnedFromGameFlag))
      {
        state.FUN_002663a0_setEventFlag(3);
        return;
      }

      // FUN_00271220:43-47. The billboard, and the three flag writes that keep
      // it where it is put -- +0x04 bit 0x100 is FUN_002262C0's first test, so
      // without it the logo falls to the floor.
      entityPool_.FUN_00229c40_initialize(title::kLogoSlot, title::kLogoTypeId, descriptorTable_);
      auto &logo = entityPool_.slot(title::kLogoSlot);
      logo.halfword04 = static_cast<std::uint16_t>(logo.halfword04 | title::kLogoFlags04);
      logo.halfword08 = static_cast<std::uint16_t>(logo.halfword08 | title::kLogoFlags08);
      logo.positionY28 = title::kLogoHeight;
      if (!state.FUN_00266368_eventFlag(title::kLogoSeenFlag))
      {
        state.FUN_002663a0_setEventFlag(title::kLogoSeenFlag);
        logo.flags06 = static_cast<std::uint16_t>(logo.flags06 | title::kLogoFlags06);
      }
      // FUN_00271220:50 raises DAT_00342C8E from DAT_00354BA8, the "there is
      // save data on the card" byte. The port has no memory card, so the menu
      // it selects is never reached and nothing reads it.
      std::cout << "[title] s12_e010 module 12: logo type 0x48 in pool slot "
                << title::kLogoSlot << ", camera orbit on entity slot " << subject << '\n';
      return;
    }

    // Seven boss modules carry one flag from the boss to the player's half of
    // the battle. While DAT_0035521D is down the player's own bit in
    // DAT_0031DA0C goes up, and the character update then refuses the walk home
    // (state 120) and the held-button second half of the kind-0 release. Module
    // 11 raises bit 1 rather than bit 0; both are read by the same tests, bar
    // one that looks at bit 0 alone.
    const std::int16_t module = DAT_0032536c_sceneModule_;
    if (mode == 1 && (module == 4 || module == 11 || module == 16))
    {
      DAT_0035521d_mayWalkHome_ = false;
    }
    if (mode == 4 && (module == 4 || module == 11 || module == 14 || module == 15 ||
                      module == 16 || module == 19 || module == 20))
    {
      const std::int32_t member = battleParty_.DAT_00354ebe_playerSlot() - 1;
      if (member >= 0 && member < static_cast<std::int32_t>(kControlBlockCount))
      {
        auto &tables = battleParty_.tables();
        const std::uint32_t at =
            kDAT_0031da0c_memberFlags2 + static_cast<std::uint32_t>(member) * 4u;
        const std::uint32_t bit = module == 11 ? 2u : 1u;
        const std::uint32_t flags = tables.read<std::uint32_t>(at);
        tables.write<std::uint32_t>(at, DAT_0035521d_mayWalkHome_ ? flags & ~bit : flags | bit);
      }
    }

    // Mode 4, the per-frame hook. Modules 10, 18, 31 and 32 are ported below;
    // the rest are a handful of lines each against DAT_0031DA0C and
    // DAT_0035521D and are named rather than guessed at.
    // Module 6, FUN_0026C600, s14_e027. Its mode 1 also picks out the floor the
    // egg breaks -- the first entity placed from each of records 0..3 -- and
    // its mode 4 frees each piece when its break has played. The port's mode 1
    // runs ahead of the init entry that places them, so that half is done here
    // in mode 3, which follows the init entry as the original's mode 1 does.
    if (DAT_0032536c_sceneModule_ == 6 && mode == 3)
    {
      DAT_00573638_floorPieces_.fill(-1);
      std::size_t found = 0;
      for (std::int32_t record = 0; record < 4; ++record)
      {
        for (std::size_t slot = 10; slot < entityPool_.slotCount(); ++slot)
        {
          auto &piece = entityPool_.slot(slot);
          if (piece.typeId00 == 0 || piece.placementRecordIndex98 != record)
          {
            continue;
          }
          DAT_00573638_floorPieces_[found++] = static_cast<std::int32_t>(slot);
          piece.flags06 = static_cast<std::uint16_t>(piece.flags06 & 0xFFEFu);
          piece.scale14c = 10.0f;
          piece.scaleZ150 = 10.0f;
          piece.facingRadians5c = 4.712388038635254f; // DAT_00352D34
          break;
        }
      }
    }
    if (DAT_0032536c_sceneModule_ == 6 && mode == 4)
    {
      for (std::int32_t &piece : DAT_00573638_floorPieces_)
      {
        if (piece < 0)
        {
          continue;
        }
        const auto slot = static_cast<std::size_t>(piece);
        const auto &entity = entityPool_.slot(slot);
        if (entity.animationA0 == 1 && (entity.flags06 & 1u) != 0)
        {
          orphen::ported::entity::FUN_00265ec0_destroy_entity(
              slot, actorEnvironment(orphen::ported::kNominalFrameTicks));
          piece = -1;
        }
      }
    }

    // FUN_0026C600's tail is module 10's, to the letter.
    if (mode == 4 && (DAT_0032536c_sceneModule_ == 6 || DAT_0032536c_sceneModule_ == 10))
    {
      const std::int32_t member = battleParty_.DAT_00354ebe_playerSlot() - 1;
      if (member >= 0 && member < static_cast<std::int32_t>(kControlBlockCount))
      {
        auto &tables = battleParty_.tables();
        const std::uint32_t at =
            BattleTables::controlBlock(static_cast<std::uint32_t>(member)) +
            control::kPendingAction0e;
        // 0x85 becomes 0x84 -- this fight has no second half to the kind-0
        // release -- and 0x87, the walk home, becomes the plain idle.
        if (tables.read<std::uint8_t>(at) == 0x85)
        {
          tables.write<std::uint8_t>(at, 0x84);
        }
        if (tables.read<std::uint8_t>(at) == 0x87)
        {
          tables.write<std::uint8_t>(at, 6);
        }
      }
    }
    // Module 18, FUN_0026C980 -- **s14_e031, the spell-reward scene**. Its
    // mode-4 hook is two lines and it is the gate the whole cutscene hangs on:
    //
    //     if (FUN_00266368(0x35D) && sGpffffaf5c == 0) FUN_002663a0(0x35E);
    //
    // The script raises flag 861 when the demo cast goes off and then parks the
    // scheduler's channel 1 on a record gated on **flag 862**, which nothing in
    // the script ever sets. This is what sets it, and `sGpffffaf5c` is
    // DAT_00354ECC -- the summon's battle-interrupt word -- so the beat waits
    // exactly as long as a level-5 summon is on screen and fires the frame
    // after it clears. With no summon spawned the two are one frame apart,
    // which is the no-summon case the original takes too.
    else if (mode == 4 && DAT_0032536c_sceneModule_ == 18)
    {
      if (sceneScript_.state().FUN_00266368_eventFlag(0x35D) &&
          battleParty_.DAT_00354ecc() == 0)
      {
        sceneScript_.state().FUN_002663a0_setEventFlag(0x35E);
      }
    }
    // Module 32, FUN_0026D838 -- **s01_e014's forced camera**, and the first
    // mode-4 hook in the port that a *field* scene needs. The zone scripts do
    // not move the camera themselves; they raise flags and this hook answers.
    //
    //     718 (0x2CE)  a camera zone is active
    //     719 (0x2CF)  build the move       -- cleared here when it is built
    //     720 (0x2D0)  run the move         -- cleared here when it finishes
    //
    // The script's side is a four-state machine per zone: state 0 takes control
    // with 0x6D, pins the actor (+0x04 |= 0x4100, +0x06 |= 0x10) and sets 719;
    // state 1 waits for 719 to come back down and then sets 720; state 2 waits
    // for 720; state 3 undoes all of it and gives control back. **Nothing in
    // the script ever clears either flag**, so with no hook the lead is locked
    // in state 10 for good -- which is what "Orphen freezes on the panel and I
    // can't do anything" is.
    //
    // The move itself is a two-knot eye curve from wherever the camera is to
    // `(15.0, lead+0x24, min(lead+0x28 + 1.0, 3.5))` and a one-knot look-at
    // curve holding the current look point, stepped over 0x3C0 ticks -- 30
    // frames at the nominal 0x20. `iGpffffb64c` is that per-frame tick and is
    // only ever assigned 0x20 (FUN_002239C8:27, :102), so frameTicks is it.
    //
    // FUN_0026D640, module 31 -- s01_e013's forced-camera panels. The same
    // 718/719/720 handshake module 32 runs, with a longer move and a
    // destination chosen from the script's own work array rather than computed
    // off the lead. Nothing in the script blob ever clears 719 or 720, so
    // without this hook the lead takes control on the panel (0x6D) and sits in
    // state 10 for the rest of the scene.
    else if (mode == 4 && DAT_0032536c_sceneModule_ == 31)
    {
      auto &state = sceneScript_.state();
      if (!state.FUN_00266368_eventFlag(0x2CE))
      {
        return;
      }
      if (state.FUN_00266368_eventFlag(0x2CF))
      {
        const auto &lead = entityPool_.leadPlayer();
        // FUN_0026D640's four destinations, keyed on work[58]. The triple is
        // written in stack order (x, +0x24, height); DAT_0058BED0 and
        // DAT_0058BED4 are entity pool slot 0's +0x20 and +0x24, the lead's
        // position, because the pool base is 0x0058BEB0.
        //
        // **Cases 0, 3 and 4 write no destination at all** -- the original
        // leaves the three stack words holding whatever the last call left
        // there and builds a move to that. There is nothing to reproduce, so
        // the move is skipped and the flag still comes down, which keeps the
        // script's state machine running instead of wedging it.
        const std::uint32_t selector = state.DAT_00355060_work[58];
        const bool work63 = state.DAT_00355060_work[63] != 0;
        std::optional<orphen::ported::psm2::Vec3> destination;
        switch (selector)
        {
        case 1:
          destination = orphen::ported::psm2::Vec3{8.5f, 6.0f, 9.5f};
          break;
        case 2:
          // DAT_00352D40, 1.7 in the ELF.
          destination = orphen::ported::psm2::Vec3{1.7f, lead.positionZ24, 4.5f};
          break;
        case 5:
          destination = orphen::ported::psm2::Vec3{lead.positionX20 + 0.5f, 5.5f,
                                                   work63 ? 5.5f : 3.5f};
          break;
        case 6:
          // The same panel mirrored: only the +0x24 term changes sign.
          destination = orphen::ported::psm2::Vec3{lead.positionX20 + 0.5f, -5.5f,
                                                   work63 ? 5.5f : 3.5f};
          break;
        default:
          break;
        }

        if (destination.has_value())
        {
          const std::array<orphen::ported::psm2::Vec3, 2> eyePoints{
              fieldCamera_.DAT_0058c0a8_eye(), *destination};
          const std::array<orphen::ported::psm2::Vec3, 1> lookAtPoints{
              fieldCamera_.DAT_0058be90_lookAt()};
          fieldCamera_.FUN_00217e18_release_manual_camera(false);
          fieldCamera_.FUN_00217fe8_set_camera_path(eyePoints, {}, {}, lookAtPoints);
        }
        else if (!DAT_00355234_selectorReported_)
        {
          DAT_00355234_selectorReported_ = true;
          std::cout << "[panel] module 31 camera zone with work[58]=" << selector
                    << ", which FUN_0026D640 builds no destination for\n";
        }
        DAT_00355234_cameraElapsed_ = 0;
        state.FUN_002663d8_clearEventFlag(0x2CF);
      }
      else if (state.FUN_00266368_eventFlag(0x2D0))
      {
        DAT_00355234_cameraElapsed_ += static_cast<int>(frameTicks);
        // `< 0x781`, so the sample at exactly the duration is taken and the
        // flag comes down on the frame after it. Module 32's move is 0x3C0.
        if (DAT_00355234_cameraElapsed_ < 0x781)
        {
          fieldCamera_.FUN_00217f38_step_camera_path(DAT_00355234_cameraElapsed_, 0x780);
        }
        else
        {
          state.FUN_002663d8_clearEventFlag(0x2D0);
        }
      }
    }
    else if (mode == 4 && DAT_0032536c_sceneModule_ == 32)
    {
      auto &state = sceneScript_.state();
      if (!state.FUN_00266368_eventFlag(0x2CE))
      {
        return;
      }
      if (state.FUN_00266368_eventFlag(0x2CF))
      {
        const auto &lead = entityPool_.leadPlayer();
        float height = lead.positionY28 + 1.0f;
        if (3.5f < height)
        {
          height = 3.5f;
        }
        const std::array<orphen::ported::psm2::Vec3, 2> eyePoints{
            fieldCamera_.DAT_0058c0a8_eye(),
            orphen::ported::psm2::Vec3{15.0f, lead.positionZ24, height}};
        const std::array<orphen::ported::psm2::Vec3, 1> lookAtPoints{
            fieldCamera_.DAT_0058be90_lookAt()};

        // FUN_00217E88's own two lines: drop whatever camera is installed, then
        // build. No roll/zoom curve -- the two-curve installer has none.
        fieldCamera_.FUN_00217e18_release_manual_camera(false);
        fieldCamera_.FUN_00217fe8_set_camera_path(eyePoints, {}, {}, lookAtPoints);
        iGpffffb2c8_cameraElapsed_ = 0;
        state.FUN_002663d8_clearEventFlag(0x2CF);
      }
      else if (state.FUN_00266368_eventFlag(0x2D0))
      {
        iGpffffb2c8_cameraElapsed_ += static_cast<int>(frameTicks);
        // `< 0x3c1`, so the sample at exactly the duration is taken and the
        // flag comes down on the frame after it.
        if (iGpffffb2c8_cameraElapsed_ < 0x3C1)
        {
          fieldCamera_.FUN_00217f38_step_camera_path(iGpffffb2c8_cameraElapsed_, 0x3C0);
        }
        else
        {
          state.FUN_002663d8_clearEventFlag(0x2D0);
        }
      }
    }
    // Module 12, FUN_00271220 -- **the title screen**. Its mode 4 is one line,
    // `(*PTR_FUN_003256F8[DAT_00342B7D])(DAT_00342B7D)`,
    // and the port walks states 0, 1, 2 and 5 of that table's twelve, with a
    // shim standing in for state 3's menu. The rest are the menu's other rows
    // (load, options, the attract demo) and are not ported.
    else if (mode == 4 && DAT_0032536c_sceneModule_ == orphen::ported::scene::kTitleSceneModule &&
             titleScreenActive_)
    {
      namespace title = orphen::ported::scene;
      // FUN_00271470, state 0. One frame: start the music and clear both of
      // the counters state 1 runs on. Its other arms read flag 0x511 and pick
      // a menu state, which is the returning-from-a-game path mode 3 already
      // declined to build a logo for.
      if (DAT_00342b7d_titleState_ == 0)
      {
        soundEngine_.FUN_00205d90_play_slot(title::kTitleMusicSlot, title::kTitleMusicFader);
        DAT_0058c048_titleIdleTicks_ = 0;
        DAT_00342b7d_titleState_ = 1;
      }
      // FUN_00271558, state 1.
      else if (DAT_00342b7d_titleState_ == 1)
      {
        // FUN_00272100, the prompt, then FUN_00272010, the orbit. The original
        // draws before it moves, so the sprite published here is the one that
        // goes out with this frame.
        titlePromptVisible_ = true;

        const std::uint32_t subject = sceneScript_.state().DAT_00355060_work[1];
        if (subject < entityPool_.slotCount())
        {
          const auto &actor = entityPool_.slot(static_cast<std::size_t>(subject));
          const float angle = DAT_0058c04c_titleOrbitAngle_;
          const float radius = fieldCamera_.followDistance();
          const float pitch = fieldCamera_.followPitch();
          fieldCamera_.FUN_00217d40_set_eye(
              orphen::ported::psm2::Vec3{actor.positionX20 - radius * std::cos(angle),
                                         actor.positionZ24 - radius * std::sin(angle),
                                         actor.positionY28 + radius * std::sin(pitch)});
          // FUN_00272010:21-22. The angle is advanced *after* the eye is
          // placed, and wrapped on the way back in.
          DAT_0058c04c_titleOrbitAngle_ = orphen::ported::model::FUN_00216690_wrap_angle(
              angle + static_cast<float>(frameTicks) * title::kOrbitRadiansPerTick);
        }

        // FUN_00271558:24-35, `uGpffffb686 & 0x840` -- START or Cross. The
        // state goes to 2 and the teardown runs in the same call: the eye is
        // put back at orbit angle 0 around **slot 0** (not the subject), and
        // the logo and the two entities named by work words 8 and 9 are
        // released. The `* 0xEC` there is a short-array index, so the stride
        // is the pool's 0x1D8.
        if ((uGpffffb686_pressedPad_ & title::kStartOrConfirmMask) != 0)
        {
          DAT_00342b7d_titleState_ = 2;
          titlePromptVisible_ = false;
          const auto &lead = entityPool_.leadPlayer();
          const float radius = fieldCamera_.followDistance();
          fieldCamera_.FUN_00217d40_set_eye(orphen::ported::psm2::Vec3{
              lead.positionX20 - radius * std::cos(0.0f), lead.positionZ24 - radius * std::sin(0.0f),
              lead.positionY28 + radius * std::sin(fieldCamera_.followPitch())});
          const auto &work = sceneScript_.state().DAT_00355060_work;
          for (const std::uint32_t slot :
               {static_cast<std::uint32_t>(title::kLogoSlot), work[8], work[9]})
          {
            if (slot < entityPool_.slotCount())
            {
              orphen::ported::entity::FUN_00265ec0_destroy_entity(
                  slot, entityPool_, &sceneScript_.state().DAT_00343888_lights);
            }
          }
          std::cout << "[title] START at frame " << frameCount_ << '\n';
        }

        // FUN_00271558:35-38. The logo's other two angles come from the
        // camera too: +0x154 takes the pitch (fGpffffb6d8) and +0x158 the roll
        // (uGpffffb6dc), every frame, so the billboard leans back with the
        // view. FUN_002255B8 only turns it; without this it stands bolt
        // upright under a camera looking down at it, and reads as a
        // trapezoid. The test is the slot's type word, so a logo released by
        // the START branch above is skipped.
        if (entityPool_.status(title::kLogoSlot) != orphen::ported::entity::SlotStatus::Free &&
            entityPool_.slot(title::kLogoSlot).typeId00 > 0)
        {
          auto &logo = entityPool_.slot(title::kLogoSlot);
          logo.rotationX154 = fieldCamera_.pitchRadians();
          logo.rotationY158 = fieldCamera_.uGpffffb6dc_roll();
        }

        // FUN_00271558:41. The timer the attract demo is handed off at. The
        // demo playback is not ported, so this is accumulated and reported
        // rather than acted on -- see the note in title_screen.h.
        DAT_0058c048_titleIdleTicks_ += static_cast<std::int32_t>(frameTicks);
        if (DAT_0058c048_titleIdleTicks_ >= title::kAttractTimeout && !titleAttractReported_)
        {
          titleAttractReported_ = true;
          std::cout << "[title] idle past 0x" << std::hex << title::kAttractTimeout << std::dec
                    << " ticks; the original hands off to the attract demo here, which is"
                       " not ported\n";
        }
      }
      // FUN_00271858, state 2: wait for the logo's slot to be free (FUN_00265EC0
      // on it if its +0x06 bit 0 asks), then raise flag 0x511 and open the
      // new game / load menu -- FUN_00236780(0, DAT_00342C8E) -- as state 3.
      else if (DAT_00342b7d_titleState_ == 2)
      {
        auto &logo = entityPool_.slot(title::kLogoSlot);
        if (logo.typeId00 < 1)
        {
          sceneScript_.state().FUN_002663a0_setEventFlag(title::kReturnedFromGameFlag);
          DAT_00342b7d_titleState_ = 3;
        }
        else if ((logo.flags06 & 1u) != 0)
        {
          orphen::ported::entity::FUN_00265ec0_destroy_entity(
              title::kLogoSlot, entityPool_, &sceneScript_.state().DAT_00343888_lights);
        }
      }
      // State 3, FUN_002718F0, is the menu. **This is the port's shim**: the
      // menu is not ported, so START is taken to mean its "New Game" row --
      // FUN_002369B0 returning 0 -- on the first frame it is up. Case 0 is:
      //
      //   DAT_00342B7E = DAT_00342C8E = 0;  FUN_002663A0(0);
      //   FUN_002663A0(0x500);  uGpffffad54 = uGpffffad48 = 1;  state 5
      //
      // Flag 0 is what s12_e010's script is waiting on: it stands the actor
      // up, fades, and asks for s01_e012 itself. Flag 0x500 is what makes that
      // load a new game (FUN_0022A418:42). The two gates are the plume and
      // haze pools', which FUN_00271858 closed for the menu and this reopens;
      // with no menu frame between them the pair is a no-op here.
      else if (DAT_00342b7d_titleState_ == 3)
      {
        sceneScript_.state().FUN_002663a0_setEventFlag(title::kNewGameScriptFlag);
        sceneScript_.state().FUN_002663a0_setEventFlag(title::kNewGameFlag);
        DAT_00342b7d_titleState_ = 5;
        std::cout << "[title] menu shim: New Game at frame " << frameCount_ << '\n';
      }
      // State 5, FUN_00271AD0: the orbit, but only under the DAT_003555C7
      // cheat byte, which retail leaves at 0. Nothing else -- the script
      // does the rest.
    }
    else if (mode == 4)
    {
      // Named in --battle-report rather than on stdout: eighteen of the
      // thirty-three modules belong to field scenes -- s01_e024 is module 13 --
      // and a line per scene load would be noise in every run that never looks
      // at the battle module.
      sceneModuleReported_ = true;
    }
  }

  void PortRuntime::FUN_0022cde8_load_background_models()
  {
    // FUN_0022CDE8's `param_2 == 0` arm clears all four descriptors before
    // installs anything, so a scene that names no backdrop leaves none behind.
    for (auto &slot : DAT_00345a18_backgrounds_)
    {
      slot = orphen::ported::render::BackgroundSlot{};
    }

    const auto loadedScene = mapViewer_.loadedDiscScene();
    const auto *resources = mapViewer_.loadedSceneResources();
    if (!loadedScene.has_value() || resources == nullptr)
    {
      return;
    }

    const std::int16_t resourceId = itemDatabase_.FUN_0022cde8_backgroundResource(
        static_cast<std::int32_t>(loadedScene->section),
        static_cast<std::int32_t>(DAT_003555d3_groupEScene_
                                      ? static_cast<std::uint32_t>(DAT_003551f8_groupEntry_)
                                      : loadedScene->entry),
        DAT_003555d3_groupEScene_);
    if (resourceId == 0)
    {
      return;
    }

    FUN_0022cd88_load_background_model(resourceId, 0);
  }

  void PortRuntime::FUN_0022cd88_load_background_model(std::int16_t resourceId, std::int32_t index)
  {
    if (index < 0 || static_cast<std::size_t>(index) >= DAT_00345a18_backgrounds_.size())
    {
      return;
    }

    const auto *resources = mapViewer_.loadedSceneResources();
    if (resources == nullptr)
    {
      return;
    }

    // FUN_0022CD88: FUN_00223268(2, id, arena) -- archive index 2 is the scene
    // bundle's geometry category, the one the PSM2 map also comes out of. A
    // negative return only prints 0x34c1a8; the parse runs on the arena either
    // way, which is why a missing record here still clears the descriptor.
    const auto *record =
        resources->find(orphen::harness::kMapCategory, static_cast<std::uint16_t>(resourceId));
    if (record == nullptr)
    {
      std::cout << "[background] resource 0x" << std::hex << resourceId << std::dec
                << " has no category 2 record in this bundle\n";
      return;
    }

    auto &slot = DAT_00345a18_backgrounds_[static_cast<std::size_t>(index)];
    slot.resourceId = static_cast<std::uint16_t>(resourceId);
    slot.model = orphen::ported::render::FUN_0022ce60_parse_psb4(resources->decodeRecord(*record));
    // FUN_0022CE60:31 seeds *every* install this way: shade 0x80 and angle 0.
    // The "slots 1..3 start invisible" note belongs to FUN_0022CDE8's clear,
    // not to the parse -- an 0xE5 into slot 2 draws the moment it lands.
    slot.DAT_00345a38_shade = 0x80;
    slot.DAT_00345a34_angleZ = 0.0f;

    if (!slot.model.valid)
    {
      std::cout << "[background] resource 0x" << std::hex << resourceId << std::dec
                << " did not parse: " << slot.model.diagnostic << "\n";
      return;
    }
    std::cout << "[background] psb4 0x" << std::hex << resourceId << std::dec << " -> slot "
              << index << " verts=" << slot.model.vertices.size()
              << " prims=" << slot.model.primitives.size() << " shade=0x" << std::hex
              << static_cast<int>(slot.DAT_00345a38_shade) << std::dec << "\n";
  }

  void PortRuntime::FUN_00265200_set_background_slot(std::int32_t index,
                                                     std::uint8_t shade,
                                                     float angleZ)
  {
    if (index < 0 || static_cast<std::size_t>(index) >= DAT_00345a18_backgrounds_.size())
    {
      return;
    }
    auto &slot = DAT_00345a18_backgrounds_[static_cast<std::size_t>(index)];
    slot.DAT_00345a38_shade = shade;
    slot.DAT_00345a34_angleZ = angleZ;
  }

  void PortRuntime::FUN_0020c290_publish_background_quads(std::uint32_t frameTicks)
  {
    std::vector<orphen::ported::render::BackgroundQuad> quads;
    if (!drawBackgroundModels_)
    {
      mapViewer_.setBackgroundQuads(std::move(quads));
      return;
    }
    // FUN_0020BEC8:43-45. The model rides the camera in x and y, and sits a
    // fixed 0.4 above the eye.
    const auto &eye = fieldCamera_.pose().eye;
    const orphen::ported::psm2::Vec3 origin{
        eye.x, eye.y, eye.z + orphen::ported::render::kfGpffff808c_backgroundLift};

    // FUN_0020C290 counts *down* from DAT_00345A84, so slot 3 is drawn first
    // and slot 0 last. Only s01_e013's slot 0 is ever filled in this slice,
    // but the order is free to keep and would matter the moment it is not.
    for (std::size_t index = DAT_00345a18_backgrounds_.size(); index-- > 0;)
    {
      auto &slot = DAT_00345a18_backgrounds_[index];
      // FUN_0020C2F0:20-31. Behind the shade test, so a slot that is hidden
      // does not advance either.
      if (slot.drawable())
      {
        orphen::ported::psm2::FUN_00225940_step_uv_animation(slot.model.uvAnimation, frameTicks);
      }
      orphen::ported::render::FUN_0020c2f0_build_background_quads(slot, origin, quads);
    }
    if (printRenderReport_ && !backgroundReported_ && !quads.empty())
    {
      backgroundReported_ = true;
      std::cout << "[background] " << quads.size() << " quads at origin (" << origin.x << ", "
                << origin.y << ", " << origin.z << ")";
      if (!quads.empty())
      {
        std::cout << " first corner (" << quads.front().corner[0].x << ", "
                  << quads.front().corner[0].y << ", " << quads.front().corner[0].z
                  << ") slot " << quads.front().textureSlot << " mode "
                  << quads.front().blendMode << " alpha "
                  << static_cast<int>(quads.front().colour[3]);
      }
      std::cout << "\n";
    }
    mapViewer_.setBackgroundQuads(std::move(quads));
  }

  // FUN_002678D8.
  void PortRuntime::FUN_002678d8_keep_view_angles()
  {
    const auto &lead = entityPool_.leadPlayer();
    const auto &eye = fieldCamera_.DAT_0058c0a8_eye();
    uGpffffbdc4_keptFacing_ = lead.facingRadians5c;
    uGpffffbdc0_keptBearing_ = std::atan2(lead.positionZ24 - eye.y, lead.positionX20 - eye.x);
  }

  // FUN_00267928. The last two stores, uGpffffb0a4 and fGpffffb6d4, are the
  // camera yaw; the port steers by the live yaw and so has only the second.
  void PortRuntime::FUN_00267928_restore_view_angles(std::int32_t degrees)
  {
    constexpr float kfGpffff8d98_turn = 6.28318405f; // 0x00352D08
    const float turn = (static_cast<float>(degrees) * kfGpffff8d98_turn) / 360.0f;
    auto &lead = entityPool_.leadPlayer();
    lead.facingRadians5c =
        orphen::ported::model::FUN_00216690_wrap_angle(uGpffffbdc4_keptFacing_ + turn);
    fieldCamera_.FUN_00216a18_place_behind(
        orphen::ported::model::FUN_00216690_wrap_angle(uGpffffbdc0_keptBearing_ + turn),
        orphen::ported::psm2::Vec3{lead.positionX20, lead.positionZ24, lead.positionY28});
    fieldCamera_.fGpffffb6d4_setYaw(orphen::ported::model::FUN_00216690_wrap_angle(
        fieldCamera_.yawRadians() + turn));
    publishCameraEntity();
  }

  void PortRuntime::loadSceneForCurrentMap()
  {
    // FUN_0022A418:29, ahead of everything that moves the lead or the camera.
    FUN_002678d8_keep_view_angles();

    // FUN_0022a418:49 sets DAT_003555d3 from bit 0x20000 of the scene request,
    // which FUN_002610a8 raises for every group-0xE destination -- MCB0
    // section 14, the battle section. A scene reached through the doorway gets
    // the flag from FUN_002239c8_service_scene_change; a scene loaded straight
    // from `--scene sNN_eMMM` never went through a request at all, so the flag
    // stayed clear and `--scene s14_e012` ran with battle mode off. That is a
    // divergence, not a harness convenience: the same scene arrived at in game
    // has the flag set, and FUN_0025b6d0 already branches on it.
    if (const auto loadedScene = mapViewer_.loadedDiscScene();
        loadedScene.has_value() && loadedScene->section == kGroupEScene)
    {
      DAT_003555d3_groupEScene_ = true;
      // Same divergence, one variable along: FUN_002610A8 writes DAT_003551F8
      // for a scene arrived at through a request, and a `--scene s14_eNNN` load
      // never made one. FUN_0022A288 indexes the section-14 descriptor list by
      // it, so leaving it at zero picks entry 0's module rather than this
      // scene's.
      DAT_003551f8_groupEntry_ = static_cast<int>(loadedScene->entry);
    }

    // FUN_0022A418:257, FUN_00237B38(0) just ahead of FUN_0023F288: no dialogue
    // window survives a scene load. Left up, it reads as busy in the next scene
    // and FUN_00224FF0 refuses the field menu and the area map there.
    dialogueStream_.FUN_00237b38_terminate(sceneScript_.state());

    // FUN_0023f288, which FUN_0022a418 runs on every scene load: wipe the
    // battle module, then re-seed the loadout the way the same function does.
    battleParty_.FUN_0023f288_reset();
    battleEncounter_.FUN_0023f288_reset();
    // FUN_0022A360, which runs earlier in FUN_0022A418 than the mode 0 / mode 1
    // pair below but reads the same descriptor. The group-0xE arm indexes by
    // entry number; everything else matches the descriptor's own +0x00.
    if (const auto loadedScene = mapViewer_.loadedDiscScene(); loadedScene.has_value())
    {
      DAT_0032536c_sceneModule_ = itemDatabase_.FUN_0022a360_sceneModule(
          static_cast<std::int32_t>(loadedScene->section),
          static_cast<std::int32_t>(DAT_003555d3_groupEScene_
                                        ? static_cast<std::uint32_t>(DAT_003551f8_groupEntry_)
                                        : loadedScene->entry),
          DAT_003555d3_groupEScene_);
    }
    else
    {
      DAT_0032536c_sceneModule_ = -1;
    }
    // FUN_0022A418:107-112, straight after FUN_0022A360: the descriptor's
    // +0x0C bit 0x8000 decides, per scene, whether the area map is available.
    // Event flag 0x512 is rewritten on every load -- it is not story progress
    // -- and FUN_00224FF0 silently ignores Left while it is clear.
    if (const auto loadedScene = mapViewer_.loadedDiscScene(); loadedScene.has_value())
    {
      constexpr std::uint16_t kSceneNoAreaMap = 0x8000;
      const auto sceneFlags = itemDatabase_.FUN_0022a418_sceneFlags0c(
          static_cast<std::int32_t>(loadedScene->section),
          static_cast<std::int32_t>(DAT_003555d3_groupEScene_
                                        ? static_cast<std::uint32_t>(DAT_003551f8_groupEntry_)
                                        : loadedScene->entry),
          DAT_003555d3_groupEScene_);
      if (sceneFlags.has_value())
      {
        auto &flagState = sceneScript_.state();
        if ((*sceneFlags & kSceneNoAreaMap) == 0)
        {
          flagState.FUN_002663a0_setEventFlag(orphen::ported::scene::kAreaMapEventFlag);
        }
        else
        {
          flagState.FUN_002663d8_clearEventFlag(orphen::ported::scene::kAreaMapEventFlag);
        }
      }
    }
    sceneModuleReported_ = false;
    // Module 12's own state. The original keeps DAT_00342B7D across a load and
    // lets mode 3 reset it; the port clears the whole set here so a scene that
    // is not the title screen can never inherit a live orbit or prompt.
    titleScreenActive_ = false;
    titlePromptVisible_ = false;
    islandMapTextDrawn_ = false;
    titleAttractReported_ = false;
    DAT_00342b7d_titleState_ = 0;
    DAT_0058c04c_titleOrbitAngle_ = 0.0f;
    DAT_0058c048_titleIdleTicks_ = 0;
    // FUN_0022A418:134, immediately after FUN_0025B600 and before the module's
    // mode 0 hook -- the backdrop is in place before any script can run.
    FUN_0022cde8_load_background_models();
    // FUN_002D86B0 and FUN_00265EC0, bound before the module's mode 1 can ask
    // for a cursor.
    battleParty_.bindTargetMarkers(battleEnvironment(), [this](std::int32_t slot) {
      if (slot < 0 || static_cast<std::size_t>(slot) >= entityPool_.slotCount())
      {
        return;
      }
      orphen::ported::entity::FUN_00265ec0_destroy_entity(
          static_cast<std::size_t>(slot), actorEnvironment(orphen::ported::kNominalFrameTicks));
    });
    // FUN_0022A418:264-266. Mode 0, the scene's own load hook, then mode 1
    // after FUN_0025B6D0 -- which is where the marker table is installed.
    // Module 2's mode 0 spawns an entity, so it waits for the pool clear and
    // runs from runSceneScript, just ahead of the init entry.
    if (!uVar17_islandMapDetour_)
    {
      if (DAT_0032536c_sceneModule_ != orphen::ported::scene::kIslandMapModule)
      {
        FUN_0032536c_scene_module(0);
      }
      FUN_0032536c_scene_module(1);
    }
    battleParty_.FUN_0022a418_propagate_loadout(DAT_003555d3_groupEScene_);
    // FUN_00251CD0, the player controller's reset under FUN_0022A418: among
    // its dozen clears, the death latch that closes FUN_00224FF0.
    cGpffffb6d0_deathLatch_ = false;
    leadPlayer_.FUN_00251cd0_reset_slide();

    // Models bind before the script runs, so the spawn path can report a
    // missing model at the moment it spawns the entity that wanted it.
    modelStore_.initialize(mapViewer_.loadedSceneResources(), discRoot_, &descriptorTable_);
    if (pendingMapTextureSeed_.has_value())
    {
      seedMapTextureSlotsFrom(*pendingMapTextureSeed_);
      pendingMapTextureSeed_.reset();
    }

    // FUN_0022a418:50 sets DAT_00355208 from DAT_003551f4, the stage number of
    // the scene being entered -- s01_e024 is stage 1. That is the bank
    // FUN_00229980 uses for the 0x272 type range.
    //
    // DAT_003551f4 is not simply "the section the bundle came from". For every
    // load the port used to do they are the same, so this used to read the
    // section off the loaded scene -- but a group-0xE load does not touch
    // DAT_003551f4 at all (FUN_002610a8 writes only DAT_003551f8), so an
    // s01_e012 handoff pulls its bundle out of section 14 while its props still
    // come from stage 1's bank. Adopting the loaded section here instead would
    // ask for bank 14, which does not exist.
    if (!DAT_003555d3_groupEScene_)
    {
      const auto loadedScene = mapViewer_.loadedDiscScene();
      DAT_003551f4_sceneSection_ = loadedScene.has_value() ? static_cast<int>(loadedScene->section) : -1;
      DAT_003551f0_sceneEntry_ = loadedScene.has_value() ? static_cast<int>(loadedScene->entry) : -1;
    }
    //
    // Only the seed, though: opcode 0x3C writes DAT_00355208 outright, and a
    // group-0xE scene uses it to replace exactly this inheritance.
    applyMapPropBank(DAT_003551f4_sceneSection_);
    // The original runs mode 2 between the seed and modes 0/1 (FUN_0022A418:
    // 50, 187, 264); the port seeds after 0/1, so mode 2 has to follow the
    // seed here or the seed would undo it. Nothing in a ported mode 0 or 1
    // reads the bank.
    if (!uVar17_islandMapDetour_)
    {
      FUN_0032536c_scene_module(2);
    }

    modelStore_.FUN_00221fd8_bind_boot_textures();
    // FUN_0022a178 is not here: it needs FUN_0025B600's table, and the port
    // reads the script later, in runSceneScript.
    // FUN_00238c90, which the original runs inline in FUN_00221fd8 on the
    // decoded buffer before it hands it to the slot. Same measurement, one
    // step later.
    dialogueFont_.FUN_00238c90_measure(
        0, modelStore_.textureSlots().slot(orphen::ported::text::kFontSlotLow).texture);
    dialogueFont_.FUN_00238c90_measure(
        1, modelStore_.textureSlots().slot(orphen::ported::text::kFontSlotHigh).texture);
    // The cutscene subtitle walk needs the same width table before it can place
    // a glyph, and the sheets have only just been decoded.
    dialogueStream_.setFont(&dialogueFont_);
    // FUN_0022a418 lines 190-197 bind the lead player's model before the
    // scene script runs, straight through FUN_00221d20 with the default bank
    // rather than through FUN_00266118. It reads the party leader from
    // DAT_0058beb0 and *forces it to 1 when it is zero*, which is what
    // happens here: the pool's lead slot has not been given its type yet at
    // this point in the load, so without that default the preload list would
    // claim slot 10 and every scene texture would land one slot early.
    //
    // On a reload the pool still holds the previous scene's leader, which is
    // also what the original does -- DAT_0058beb0 is party state and survives
    // the scene change.
    constexpr std::uint32_t kDAT_0058beb0_defaultLeader = 1;
    const std::uint32_t leader = entityPool_.leadPlayer().typeId00 != 0
                                     ? entityPool_.leadPlayer().typeId00
                                     : kDAT_0058beb0_defaultLeader;
    const EntityModelBinding *leaderBinding = modelStore_.bindingForTypeId(leader);

    resetLeadPlayerForLoadedMap();

    // FUN_0022a418:206, `FUN_00251dc0(0x58beb0)`: the lead player's hit points,
    // attack power and defence, off the party record loaded above. Without it
    // +0x12C stays at zero and every hit lands on FUN_00216140's "at least one
    // point" floor -- the right answer for a flyer by accident, and the wrong
    // one for anything with armour.
    sceneScript_.state().FUN_00251dc0_load_player_stats(entityPool_.leadPlayer());

    // FUN_0022a418:225-239. **Every scene load unbinds the party.** All seven
    // slots lose their flag (0x501 + slot) and their roster +0x0A goes to
    // 0x100, "not in the pool"; then only the lead's own slot, by
    // FUN_002298D0's class index, is flagged again and pointed at pool slot 0.
    // The pool is about to be cleared, so any other binding would name a slot
    // that no longer holds its character. The destination's script rebinds
    // whoever it wants -- and a battle preamble's `party_bind(n, -1)` can only
    // mark a slot deliberately empty, and so let `select_party(n)` find it,
    // because this cleared the flag first. Without it a companion carried its
    // field binding into s14_e005, the preamble left its placeholder unbound,
    // and Orphen fought alone.
    {
      auto &state = sceneScript_.state();
      for (std::uint32_t slot = 0; slot < 7; ++slot)
      {
        state.FUN_002663d8_clearEventFlag(0x501 + slot);
        state.DAT_00343692_partySlots[slot] = 0x100;
      }
      const int leadSlot = orphen::ported::entity::FUN_002298d0_character_class(
          entityPool_.leadPlayer().typeId00);
      state.FUN_002663a0_setEventFlag(0x501u + static_cast<std::uint32_t>(leadSlot));
      if (leadSlot >= 0 && static_cast<std::size_t>(leadSlot) <
                               orphen::ported::script::SceneScriptState::kPartySlotCount)
      {
        state.DAT_00343692_partySlots[leadSlot] = 0;
      }
    }

    // FUN_0022a418:287, `DAT_00355668 = 0`. Only the tick count is cleared --
    // the magnitude is left standing, exactly as the original leaves it, and
    // is overwritten by the next FUN_0022dcf0 that gets past the guard.
    DAT_00355664_cameraShake_.uGpffffb6f8_remaining = 0;

    // FUN_0022a418:256, immediately after the pool clear and before the scene
    // script runs. The lead player's model has to be bound first because the
    // anchor bone is looked up by role out of grp_0001.
    if (orphen::ported::entity::FUN_00251e40_attach_bandana(
            entityPool_, 0, descriptorTable_,
            leaderBinding != nullptr ? leaderBinding->model : nullptr))
    {
      DAT_0054ee00_bandana_ = orphen::ported::entity::BandanaState{};
      const auto &bandana = entityPool_.slot(orphen::ported::entity::kBandanaSlot);
      std::cout << "[bandana] slot " << orphen::ported::entity::kBandanaSlot << " type 0x"
                << std::hex << bandana.typeId00 << std::dec << " on bone "
                << -static_cast<int>(bandana.attachBone194) << " (role "
                << static_cast<int>(orphen::ported::entity::kBandanaAnchorBoneRole)
                << ") of the lead player\n";
    }

    runSceneScript();
  }

  void PortRuntime::reportSceneEnvironment() const
  {
    const auto &state = sceneScript_.state();
    std::cout << "[env] " << mapViewer_.loadedSourceDescription()
              << " draw=" << mapViewer_.drawDistance()
              << " fog=" << mapViewer_.fogNear() << ".." << mapViewer_.fogFar()
              << " 0x" << std::hex << mapViewer_.fogColour()
              << " light1=0x" << state.uGpffffb6fc_globalRgb
              << " light2=0x" << state.uGpffffb700_vectorRgb << std::dec << '\n';

    // The cache half of the texture slot table, which s01_e24.bin pins to
    // 0206 01bf 01bc 0204 0203 0200 0202 0201 in slots 10..17. Printed per
    // scene load so a reload can be checked against the same oracle a cold
    // start is.
    const auto &slots = modelStore_.textureSlots();
    std::cout << "[env] slots";
    for (std::size_t slot = orphen::ported::resource::kDefaultBankStart;
         slot < orphen::ported::resource::kDefaultBankStart +
                    orphen::ported::resource::kDefaultBankCount;
         ++slot)
    {
      if (slots.slot(slot).occupied())
      {
        std::cout << ' ' << slot << ':' << std::hex << std::setw(4) << std::setfill('0')
                  << slots.slot(slot).DAT_003429a8_residentId << std::dec << std::setfill(' ');
      }
    }
    std::cout << "  gen=" << slots.generation() << '\n';
  }

  // --battle-logo. **Not original behaviour**: it puts back the JP version's
  // battle-logo calls (opcode 0xDF), which the US scripts disabled in two ways.
  // `python -m tools.scrdis.battle_logo` finds both from the US disc and prints
  // the two site tables below. Every site is checked byte for byte first, so a
  // script that is not the one these were read from is left alone.
  //
  // 13 calls are wrapped in `if (0 == 1)`, which is
  //
  //     01  0E 00000000  0C 01  12  0B  <rel32>
  //     if  u32 0        u8 1   ==  end
  //
  // and turning the `==` into `!=` runs the JP code again.
  //
  // The other 85 were deleted, so the JP lines are appended to the blob and
  // jumped to. 84 of them come in pairs in the battle intro's
  // `switch (work[N])`, the same in all 42 regular encounters:
  //
  //     case 10: battle_logo_show(); reg(5, 3) |= 0x4000; reg(5, 4) |= 1;  <- cut
  //              if (flag(0x81F)) ...
  //     case 40: destroy(5); battle_logo_show(); reg(current, 8) = 1;      <- cut
  //              ramp_start(0, 90, 1, 0);                                  <- cut
  //              work[N] = 50
  //     case 50: if (ramp_step(0)) {                                       <- cut
  //                  player_lock(1); work[N] = 60 }
  //
  // Case 10 spawns the logo hidden and suspended, a preload; case 40 respawns
  // it and starts it, and case 50 holds the player for the 90-frame ramp the
  // logo plays over. The switch's case-table entries for 10, 40 and 50 are
  // pointed at a copy of the cut lines that then jumps to where the case used
  // to start, so no US byte moves. The last one is an event body in s14_e004
  // that JP has as `destroy(5); battle_logo_show(); reg(current, 8) = 1;
  // retire(-1)` and US as the bare `retire(-1)`: that five-byte instruction is
  // exactly a `goto`, which leads to the full JP body. (0x9E only empties the
  // slot; the body still runs on to its `end`, so the copy carries one.)
  //
  // The appended bytes sit past the last dialogue record, so FUN_0025ce30 never
  // takes them for text.
  void PortRuntime::restoreDisabledBattleLogo(std::vector<std::uint8_t> &script) const
  {
    struct Site
    {
      std::uint16_t entry;
      std::uint32_t offset;
    };
    static constexpr Site kFlipSites[] = {
        {1, 0x1F12},  {2, 0x13C8},  {3, 0x33EA},  {3, 0x3B81},  {3, 0x3C62},
        {4, 0x4B33},  {24, 0x1BAA}, {25, 0x2F8D}, {26, 0x3710}, {27, 0x3201},
        {28, 0x336F}, {29, 0x5694}, {30, 0x1560},
    };
    static constexpr std::uint8_t kDisabledIf[] = {0x01, 0x0E, 0x00, 0x00, 0x00, 0x00, 0x0C, 0x01, 0x12, 0x0B};
    constexpr std::size_t kOperator = 8;
    constexpr std::uint8_t kNotEqual = 0x13;

    // The offset of each intro switch's first (key, rel32) pair.
    static constexpr Site kIntroSwitches[] = {
        {4, 0x0E00},  {5, 0x07B8},  {6, 0x07B8},  {7, 0x08EC},  {8, 0x07B8},
        {9, 0x07B8},  {11, 0x07B8}, {12, 0x07B8}, {13, 0x16F0}, {14, 0x0B1C},
        {16, 0x07B8}, {17, 0x07B8}, {19, 0x07B8}, {20, 0x09CC}, {21, 0x07B8},
        {22, 0x07B8}, {23, 0x07B8}, {32, 0x07B8}, {33, 0x07B8}, {34, 0x08FC},
        {35, 0x07F8}, {36, 0x07B8}, {37, 0x07B8}, {38, 0x07B8}, {39, 0x07B8},
        {40, 0x07B8}, {41, 0x07B8}, {42, 0x0BE0}, {43, 0x07B8}, {44, 0x07B8},
        {45, 0x0E9C}, {46, 0x0A4C}, {47, 0x07B8}, {48, 0x07B8}, {49, 0x0E8C},
        {50, 0x07B8}, {51, 0x07B8}, {52, 0x07B8}, {53, 0x07B8}, {54, 0x0BD4},
        {55, 0x09CC}, {56, 0x07B8},
    };
    static constexpr std::uint32_t kIntroKeys[] = {0, 10, 20, 30, 40, 50, 60};
    constexpr std::size_t kCase0 = 0;
    constexpr std::size_t kCase10 = 1;
    constexpr std::size_t kCase40 = 4;
    constexpr std::size_t kCase50 = 5;
    constexpr Site kEventBody = {4, 0x0DD6};

    // JP's lines, from scr_jp/scr113.out (the JP s14_e005) at 0x811 and 0x996;
    // all 42 encounters have them byte for byte.
    static constexpr std::uint8_t kJpCase10[] = {
        0xDF,                                                 // battle_logo_show()
        0x79, 0x0E, 0x05, 0x00, 0x00, 0x00, 0x0B,             // reg(5, 3) |= 0x4000
        0x0E, 0x03, 0x00, 0x00, 0x00, 0x0B,
        0x0E, 0x00, 0x40, 0x00, 0x00, 0x0B,
        0x79, 0x0E, 0x05, 0x00, 0x00, 0x00, 0x0B,             // reg(5, 4) |= 1
        0x0E, 0x04, 0x00, 0x00, 0x00, 0x0B,
        0x0E, 0x01, 0x00, 0x00, 0x00, 0x0B,
    };
    static constexpr std::uint8_t kJpCase40[] = {
        0x5C, 0x0E, 0x05, 0x00, 0x00, 0x00, 0x0B,             // destroy(5)
        0xDF,                                                 // battle_logo_show()
        0x77, 0x0E, 0x00, 0x01, 0x00, 0x00, 0x0B,             // reg(current, 8) = 1
        0x0E, 0x08, 0x00, 0x00, 0x00, 0x0B,
        0x0C, 0x01, 0x0B,
        0x90, 0x0C, 0x00, 0x0B, 0x0C, 0x5A, 0x0B,             // ramp_start(0, 90, 1, 0)
        0x0C, 0x01, 0x0B, 0x0C, 0x00, 0x0B,
    };
    // `if (ramp_step(0))` up to its rel32, which skips to the case's break.
    static constexpr std::uint8_t kJpCase50Test[] = {0x01, 0x91, 0x0C, 0x00, 0x0B, 0x0B};
    // s14_e004's body is case 40's first three lines: destroy(5),
    // battle_logo_show(), reg(current, 8) = 1.
    static constexpr std::size_t kJpEventBodyLength = 24;
    static constexpr std::uint8_t kRetireSelfEnd[] = {0x9E, 0x0C, 0x01, 0x1E, 0x0B, 0x04}; // retire(-1); end

    // What each US case starts with, to check before redirecting it.
    static constexpr std::uint8_t kIfFlag81F[] = {0x01, 0x3D, 0x0E, 0x1F, 0x08, 0x00, 0x00, 0x0B, 0x0B};
    static constexpr std::uint8_t kPlayerLock1[] = {0x6D, 0x01};
    constexpr std::uint8_t kGoto = 0x03;
    constexpr std::uint8_t kAssignWork = 0x37;

    const auto scene = mapViewer_.loadedDiscScene();
    if (!scene.has_value() || scene->section != kGroupEScene)
    {
      return;
    }

    const auto readU32 = [&script](std::size_t at)
    {
      return static_cast<std::uint32_t>(script[at]) | (static_cast<std::uint32_t>(script[at + 1]) << 8) |
             (static_cast<std::uint32_t>(script[at + 2]) << 16) | (static_cast<std::uint32_t>(script[at + 3]) << 24);
    };
    // FUN_0025c220's encoding: the target less the rel32's own position.
    const auto writeRel = [&script](std::size_t at, std::size_t target)
    {
      const auto rel = static_cast<std::uint32_t>(static_cast<std::int64_t>(target) - static_cast<std::int64_t>(at));
      for (std::size_t k = 0; k < 4; ++k)
      {
        script[at + k] = static_cast<std::uint8_t>(rel >> (8 * k));
      }
    };
    const auto relTarget = [&](std::size_t at)
    {
      return static_cast<std::size_t>(static_cast<std::int64_t>(at) + static_cast<std::int32_t>(readU32(at)));
    };
    const auto startsWith = [&script](std::size_t at, std::span<const std::uint8_t> bytes)
    {
      return at + bytes.size() <= script.size() &&
             std::equal(bytes.begin(), bytes.end(), script.begin() + static_cast<std::ptrdiff_t>(at));
    };
    const auto append = [&script](std::span<const std::uint8_t> bytes)
    {
      script.insert(script.end(), bytes.begin(), bytes.end());
    };
    // Appends `goto target` and returns where it starts.
    const auto appendGoto = [&](std::size_t target)
    {
      const std::size_t at = script.size();
      script.push_back(kGoto);
      script.resize(script.size() + 4);
      writeRel(at + 1, target);
      return at;
    };

    int restored = 0;
    int skipped = 0;
    for (const Site &site : kFlipSites)
    {
      if (site.entry != scene->entry)
      {
        continue;
      }
      if (!startsWith(site.offset, kDisabledIf))
      {
        ++skipped;
        continue;
      }
      script[site.offset + kOperator] = kNotEqual;
      ++restored;
    }

    for (const Site &site : kIntroSwitches)
    {
      if (site.entry != scene->entry)
      {
        continue;
      }
      const auto pair = [&site](std::size_t index) { return site.offset + 8 * index; };
      bool matches = pair(std::size(kIntroKeys)) <= script.size();
      for (std::size_t index = 0; matches && index < std::size(kIntroKeys); ++index)
      {
        matches = readU32(pair(index)) == kIntroKeys[index] && relTarget(pair(index) + 4) < script.size();
      }
      std::size_t case0 = 0, case10 = 0, case40 = 0, case50 = 0;
      if (matches)
      {
        case0 = relTarget(pair(kCase0) + 4);
        case10 = relTarget(pair(kCase10) + 4);
        case40 = relTarget(pair(kCase40) + 4);
        case50 = relTarget(pair(kCase50) + 4);
        // case 0 is a bare `break`, case 40 starts `work[N] = 50`.
        matches = script[case0] == kGoto && startsWith(case10, kIfFlag81F) &&
                  case40 + 10 <= script.size() && script[case40] == kAssignWork &&
                  script[case40 + 7] == 0x0C && script[case40 + 8] == 50 &&
                  startsWith(case50, kPlayerLock1);
      }
      if (!matches)
      {
        skipped += 2;
        continue;
      }

      const std::size_t shim10 = script.size();
      append(kJpCase10);
      appendGoto(case10);

      const std::size_t shim40 = script.size();
      append(kJpCase40);
      appendGoto(case40);

      // if (ramp_step(0)) goto case50; else break -- JP's `else` lands on the
      // case's break, and case 0's body is that same break.
      const std::size_t shim50 = script.size();
      append(kJpCase50Test);
      const std::size_t elseRel = script.size();
      script.resize(script.size() + 4);
      appendGoto(case50);
      writeRel(elseRel, appendGoto(case0));

      writeRel(pair(kCase10) + 4, shim10);
      writeRel(pair(kCase40) + 4, shim40);
      writeRel(pair(kCase50) + 4, shim50);
      restored += 2;
    }

    if (kEventBody.entry == scene->entry)
    {
      if (startsWith(kEventBody.offset, kRetireSelfEnd))
      {
        const std::size_t shim = script.size();
        append(std::span<const std::uint8_t>(kJpCase40, kJpEventBodyLength));
        append(kRetireSelfEnd);
        script[kEventBody.offset] = kGoto;
        writeRel(kEventBody.offset + 1, shim);
        ++restored;
      }
      else
      {
        ++skipped;
      }
    }

    if (restored != 0 || skipped != 0)
    {
      std::cout << "[battle-logo] s14_e" << std::setw(3) << std::setfill('0') << scene->entry
                << std::setfill(' ') << ": restored " << restored << " logo call(s)";
      if (skipped != 0)
      {
        std::cout << ", " << skipped << " did not match and were left alone";
      }
      std::cout << '\n';
    }
  }

  void PortRuntime::FUN_0025b390_hold_field_script()
  {
    HeldFieldScript held;
    const auto blob = sceneScript_.blob();
    held.blob.assign(blob.begin(), blob.end());
    std::copy(std::begin(sceneScript_.state().DAT_00355060_work),
              std::end(sceneScript_.state().DAT_00355060_work), std::begin(held.work));
    std::copy(std::begin(sceneScript_.state().DAT_00355cf4_objectScriptSlots),
              std::end(sceneScript_.state().DAT_00355cf4_objectScriptSlots),
              std::begin(held.slots));
    heldFieldScript_ = std::move(held);
  }

  // What opcode 0x8E and, for a battle taken as won, opcode 0x8D would have
  // done, from the field scene that has just been loaded. The flags come after
  // its start entry because it reads some of them to tell a return from an
  // arrival.
  void PortRuntime::beginAtBattle(const PortRuntimeConfig::FieldVisit &visit)
  {
    for (const std::uint32_t flag : visit.raisedThere)
    {
      sceneScript_.state().FUN_002663a0_setEventFlag(flag);
    }
    // Where the lead was put, not where the start entry may have moved it for a
    // cutscene that is over by now.
    DAT_0031e668_departurePosition_ =
        DAT_00325340_requestedSpawn_.value_or(orphen::ported::psm2::Vec3{});
    if (visit.fought)
    {
      FUN_0025b390_hold_field_script();
      entityPool_.leadPlayer().typeId00 = visit.leadAfter;
      DAT_00325340_requestedSpawn_ = DAT_0031e668_departurePosition_;
      requestedSpawnFromSceneDefaults_ = false;
      DAT_003551ec_sceneRequest_ = 0x40001;
    }
    else
    {
      DAT_003551f8_groupEntry_ = visit.battle;
      DAT_003551ec_sceneRequest_ = 0x20001;
    }
    FUN_002239c8_service_scene_change(0);
  }

  void PortRuntime::runSceneScript()
  {
    scriptTrace_.reset();
    // FUN_0022a418:125-130 and FUN_0025B390. See heldFieldScript_. A battle
    // loaded from a field scene leaves the field script where it is; a battle
    // loaded from another battle (s14_e001 -> s14_e031) stacks on the same
    // field script, so only the first one takes the copy.
    const bool resumeFieldScript = (DAT_003551ec_sceneRequest_ & 0x40000u) != 0;
    if (DAT_003555d3_groupEScene_ && !sceneScriptIsGroupE_ && sceneScript_.loaded())
    {
      FUN_0025b390_hold_field_script();
    }
    // The event flags at DAT_00342B70 outlive the script: a scene that raises
    // one for the next scene to read is relying on that. s14_e001 sets BFLG 58
    // to tell s14_e031 which spell to demonstrate. Replacing the whole
    // SceneScript here threw the array away, so every such flag arrived at
    // zero; carry it over the way the hardware does. The per-map half (flags
    // 0..1023) is cleared on a genuine map change, and that decision is
    // FUN_002239c8_service_scene_change's, not this function's.
    decltype(orphen::ported::script::SceneScriptState::DAT_00342b70_flags) carriedFlags;
    std::copy(std::begin(sceneScript_.state().DAT_00342b70_flags),
              std::end(sceneScript_.state().DAT_00342b70_flags), std::begin(carriedFlags));
    // The inventory at DAT_003437B8 carries for the same reason.
    decltype(orphen::ported::script::SceneScriptState::DAT_003437b8_itemCounts) carriedItems;
    std::copy(std::begin(sceneScript_.state().DAT_003437b8_itemCounts),
              std::end(sceneScript_.state().DAT_003437b8_itemCounts), std::begin(carriedItems));
    const std::size_t carriedSelection = sceneScript_.state().DAT_00355044_currentEntity;
    // FUN_0025B390:81. Request bit 0x80000 skips the work array's clear, and
    // every field scene uses the same one at 0x00343470 -- so coming out of the
    // island map, the destination starts with s12_e001's work[127] (0x691 on
    // hardware, still there 200 frames into s03_e005).
    const bool keepWorkArray = (DAT_003551ec_sceneRequest_ & 0x80000u) != 0 &&
                               !DAT_003555d3_groupEScene_ && !sceneScriptIsGroupE_;
    decltype(orphen::ported::script::SceneScriptState::DAT_00355060_work) carriedWork;
    std::copy(std::begin(sceneScript_.state().DAT_00355060_work),
              std::end(sceneScript_.state().DAT_00355060_work), std::begin(carriedWork));
    sceneScript_ = {};
    sceneScript_.state().DAT_00355044_currentEntity = carriedSelection;
    std::copy(std::begin(carriedFlags), std::end(carriedFlags),
              std::begin(sceneScript_.state().DAT_00342b70_flags));
    std::copy(std::begin(carriedItems), std::end(carriedItems),
              std::begin(sceneScript_.state().DAT_003437b8_itemCounts));

    // FUN_0022a360's per-load seed, applied before anything scene specific.
    // Every early return below then leaves the renderer on these rather than on
    // the previous scene's -- which is what cycling maps used to do, carrying
    // one scene's fog onto every map after it.
    if (!drawDistanceOverridden_)
    {
      mapViewer_.setDrawDistance(kDAT_0032538c_defaultDrawDistance);
    }
    seedSceneEnvironmentDefaults();
    applySceneEnvironment();

    const auto *resources = mapViewer_.loadedSceneResources();
    if (resources == nullptr)
    {
      return;
    }

    // MCB category 1 is the scene script. Its resource id is scene-private and
    // is not an index into the flat SCR.BIN archive.
    const auto *record = resources->findFirst(1);
    if (record == nullptr)
    {
      std::cout << "[scr] scene has no script record\n";
      FUN_0022a178_bind_map_textures();
      return;
    }

    // On the return from a battle the field script is not read from disc again:
    // FUN_0025B390's `param_2 < 0` branch points DAT_00355058 back at the copy
    // still in memory, so anything the scene wrote into its own blob (0xD3)
    // survives too.
    const bool resumingHeldScript = resumeFieldScript && heldFieldScript_.has_value();
    if (resumeFieldScript && !resumingHeldScript)
    {
      std::cout << "[scr] battle return with no field script held (the battle was not entered"
                   " from a field scene); loading it fresh\n";
    }
    std::vector<std::uint8_t> decoded =
        resumingHeldScript ? heldFieldScript_->blob : resources->decodeRecord(*record);
    if (battleLogo_ && !resumingHeldScript)
    {
      restoreDisabledBattleLogo(decoded);
    }
    if (!scrDumpPath_.empty())
    {
      std::ofstream dump(scrDumpPath_, std::ios::binary);
      dump.write(reinterpret_cast<const char *>(decoded.data()),
                 static_cast<std::streamsize>(decoded.size()));
      std::cout << "[scr] dumped " << decoded.size() << " bytes to " << scrDumpPath_ << "\n";
    }
    // SceneScript::load rebuilds SceneScriptState, and the party stat table is
    // one of its members -- so the FUN_002294d0 pass that ran once at
    // initialize is gone the moment a scene script loads. In the original
    // DAT_00343688 is a global that outlives every scene, which is why nothing
    // reloads it there. Re-seeded here so the port's scene-scoped state means
    // the same thing.
    //
    // Without this, FUN_00251dc0 has an empty record to copy and the lead ends
    // up with zero hit points -- see the note beside the second FUN_00251dc0
    // call below for why that was invisible until the battle module.
    if (!sceneScript_.load(decoded))
    {
      std::cout << "[scr] script blob too small to hold a header (" << decoded.size() << " bytes)\n";
      FUN_0022a178_bind_map_textures();
      return;
    }
    // FUN_0025B390's `param_2 < 0` branch returns before the work-array and
    // slot-table clears, so the field's routines from before the battle --
    // s03_e002's floor poller among them -- carry on beside whatever the start
    // entry installs.
    if (resumingHeldScript)
    {
      std::copy(std::begin(heldFieldScript_->work), std::end(heldFieldScript_->work),
                std::begin(sceneScript_.state().DAT_00355060_work));
      std::copy(std::begin(heldFieldScript_->slots), std::end(heldFieldScript_->slots),
                std::begin(sceneScript_.state().DAT_00355cf4_objectScriptSlots));
    }
    if (keepWorkArray)
    {
      std::copy(std::begin(carriedWork), std::end(carriedWork),
                std::begin(sceneScript_.state().DAT_00355060_work));
    }
    if (!DAT_003555d3_groupEScene_)
    {
      heldFieldScript_.reset();
    }
    sceneScriptIsGroupE_ = DAT_003555d3_groupEScene_;
    // FUN_0022a418's order: FUN_0025B600 (inside load) fills DAT_00325394,
    // then FUN_0022A178 binds the pages it names.
    FUN_0022a178_bind_map_textures();
    sceneScript_.state().FUN_002294d0_load_party_records(characterStats_);

    // --set-event-flag <id>:0 lands here rather than in the frame loop, because
    // a scene that branches on a flag does it in its **init** entry, which has
    // already run by the time the first frame steps. s14_e031 is the case that
    // needs it: its init is an eleven-way ladder on BFLG 50..60 choosing which
    // spell to demonstrate, so the flag has to stand before the scene loads or
    // the ladder falls through every arm. Still a harness probe, not a
    // behaviour -- the game raises these from the scene before.
    std::erase_if(pendingEventFlags_, [this](const auto &probe)
    {
      if (probe.second != 0)
      {
        return false;
      }
      sceneScript_.state().FUN_002663a0_setEventFlag(probe.first);
      std::cout << "[set-event-flag] " << probe.first
                << " raised before the init entry -- a harness probe, not something the game"
                   " does here.\n";
      return true;
    });

    // FUN_0022a418:261 -> FUN_0023f318(0). The scene's encounter data is the
    // first entry of the script's own section table at header word 7; a scene
    // with no battle leaves that entry zero and the call is a no-op.
    if (battleEncounter_.FUN_0023f318_load(decoded, sceneScript_.headerWord(7),
                                           DAT_003555d3_groupEScene_))
    {
      // FUN_0023f318's tail: FUN_002471e8 and FUN_00247520, the actor paths.
      battleEncounter_.FUN_002471e8_build_paths(
          [this](std::uint32_t at, std::vector<orphen::ported::psm2::Vec3> &out)
          { return sceneScript_.FUN_0025d618_decode_waypoints(at, out); },
          [this](std::uint32_t path)
          { orphen::ported::entity::FUN_002d8808_spawn_rider(path, actorEnvironment(0)); });
      if (battleEncounter_.available())
      {
        std::cout << "[battle] encounter table at 0x" << std::hex
                  << battleEncounter_.DAT_00354eb4_actorArray() << ", master script at 0x"
                  << battleEncounter_.DAT_0031dbd8_masterScript() << std::dec << "\n";
      }
    }

    // FUN_0022a418:185 applies the scene block's draw distance before it seeds
    // the environment and before either script entry runs, so the whole chain
    // has to happen in that order: distance, then the defaults derived from it,
    // then the script, which may override any of it.
    if (const auto &scriptDrawDistance = sceneScript_.sceneDrawDistance();
        scriptDrawDistance.has_value() && !drawDistanceOverridden_)
    {
      mapViewer_.setDrawDistance(*scriptDrawDistance);
    }
    seedSceneEnvironmentDefaults();

    sceneScript_.setFUN_0025d380_body(itemDatabase_.FUN_0025d380_fadeInBody());

    // FUN_0025b2f0 copies the scene's eight music requests out of header word
    // 10, and FUN_0022a418 reaches FUN_00206840 to act on them. Both run before
    // either script entry.
    // On the way to the island map :397-405 zeroes the requests in between, so
    // every slot empties and the map is silent.
    if (uVar17_islandMapDetour_)
    {
      FUN_00206840_clear_music_for_movie();
    }
    else
    {
      startSceneMusic();
    }

    // **FUN_0022a418 places the lead before either script entry, not after.**
    // :206 is FUN_00251dc0 (the stats) and :214-224 the placement, and
    // FUN_0025b6d0 -- the init entry -- is not reached until :265. The port had
    // both after the start entry, which quietly threw away every scene that
    // places the lead itself. A section-14 scene does exactly that: s14_e012's
    // start entry runs opcode 0x55 on pool slot 0 with (-900, 300, 0) and then
    // opcode 0x77 on object register 0x0D with 575960 -- (-0.9, 0.3, 0) facing
    // 5.7596 rad, which wraps to -30 degrees. Both were being overwritten a
    // few lines later by the port's own spawn guess.
    //
    // Note the original's placement is *conditional* -- `DAT_003551EC` bit 0
    // for the position and bit 0x80000 for the facing -- and a battle entered
    // from the debug menu has that word at zero, so on hardware neither block
    // runs and the script's own placement is the only one there is.
    applySceneMarkerSpawn();

    // FUN_0022a418:206. The port's placement goes through
    // OriginalPlayerController::resetAt, a port-side construct that begins
    // `entity() = OriginalEntity{}`, so the stats have to be re-applied after
    // it rather than before. The original has no such problem: its placement
    // only moves the entity.
    sceneScript_.state().FUN_00251dc0_load_player_stats(entityPool_.leadPlayer());

    // Everything from here on is what uVar17 skips, or what the island map's
    // own load replaces before a frame is drawn.
    if (uVar17_islandMapDetour_)
    {
      return;
    }
    if (DAT_0032536c_sceneModule_ == orphen::ported::scene::kIslandMapModule)
    {
      FUN_0032536c_scene_module(0);
    }

    // FUN_0022a418 runs header word 0 and word 1 at load, from different points
    // in the bootstrap. The per-frame entry and the actor-state entries exist
    // but are not driven yet.
    const auto environment = scriptEnvironment();
    sceneScript_.FUN_0025b6d0_run_init(environment, scriptTrace_);
    const bool initClean = !sceneScript_.lastRunOverran() && !sceneScript_.lastRunHaltedOnUnimplemented();
    const std::uint16_t initHaltOpcode = sceneScript_.lastHaltOpcode();
    const std::uint32_t initHaltOffset = sceneScript_.lastHaltOffset();
    const bool initHaltedOnUnimplemented = sceneScript_.lastRunHaltedOnUnimplemented();

    // FUN_0022a418:282 and :292: the camera zoom back to 1.0 and the roll
    // flat. Without these a scene inherited whatever the last camera path
    // left -- s14_e005's victory pose ends on a zoom curve, and the field it
    // returns to came up still zoomed in.
    fieldCamera_.setZoomLog2(1.0f);
    fieldCamera_.setRoll(0.0f);

    // FUN_0022a418:284, after the init entry, so only the start entry's 0x13B
    // survives the load.
    DAT_00355657_blurLevel_ = 6;

    // FUN_0022A418:328. The climbable faces depend only on the map, so where in
    // the load this runs changes nothing.
    if (const auto *loadedMap = mapViewer_.loadedMap(); loadedMap != nullptr)
    {
      DAT_00355020_climbGraph_ = orphen::ported::entity::FUN_00257610_build_climb_graph(*loadedMap);
      mapViewer_.setClimbGraph(DAT_00355020_climbGraph_);
      if (!DAT_00355020_climbGraph_.empty())
      {
        std::cout << "[climb] " << DAT_00355020_climbGraph_.size() << " climbable faces\n";
      }
    }
    else
    {
      DAT_00355020_climbGraph_.clear();
      mapViewer_.setClimbGraph({});
    }

    // FUN_0022A418:351-357, after the init script has had its chance to turn
    // the lead and before the start script can install a camera.
    {
      const auto &lead = entityPool_.leadPlayer();
      fieldCamera_.FUN_0022a418_reset_for_scene(
          lead.facingRadians5c,
          orphen::ported::psm2::Vec3{lead.positionX20, lead.positionZ24, lead.positionY28});
      mapViewer_.setFollowCameraPose(fieldCamera_.pose());
      publishCameraEntity();
    }

    // FUN_0022A418:360-368, the arrival save prompt. One word of the fade is
    // conditional: with request bit 2 the departing scene has already faded out,
    // and the block it left at full is what the prompt sits on.
    if (const auto loadedScene = mapViewer_.loadedDiscScene(); loadedScene.has_value())
    {
      namespace scene = orphen::ported::scene;
      const auto section = static_cast<std::int32_t>(loadedScene->section);
      const auto entry = static_cast<std::int32_t>(
          DAT_003555d3_groupEScene_ ? static_cast<std::uint32_t>(DAT_003551f8_groupEntry_)
                                    : loadedScene->entry);
      const std::uint16_t descriptorFlags =
          itemDatabase_.FUN_0022a418_sceneFlags0c(section, entry, DAT_003555d3_groupEScene_)
              .value_or(0);
      const std::uint16_t shownFlag =
          itemDatabase_.FUN_0022a418_savePromptFlag0e(section, entry, DAT_003555d3_groupEScene_);
      auto &state = sceneScript_.state();
      if ((descriptorFlags & scene::kSceneArrivalSavePrompt) != 0 && shownFlag != 0 &&
          !state.FUN_00266368_eventFlag(shownFlag))
      {
        state.FUN_002663a0_setEventFlag(shownFlag);
        sceneScript_.FUN_0022a418_run_arrival_save_script(environment, scriptTrace_);
        savePrompt_.raiseOnArrival();
        DAT_00354d2c_gameMode_ = static_cast<std::uint32_t>(scene::kGameModeArrivalSavePrompt);
        if ((DAT_003551ec_sceneRequest_ & 2u) == 0)
        {
          DAT_00571dc0_screenFade_.FUN_0025d1c0_arm(true, scene::kArrivalSavePromptFadeOut, 0);
        }
        std::cout << "[save] arrival prompt, event flag 0x" << std::hex << shownFlag << std::dec
                  << '\n';
      }
    }

    // FUN_0022A418:369, `(*DAT_0032536c)(3); FUN_0025b728();`. Mode 3 is the
    // hook a scene module builds its opening shot in, and it runs between the
    // two script entries -- after the init entry has filled the work array it
    // reads and before the start entry runs. Only module 12 has a mode 3 the
    // port reaches; every other module's is unported and returns immediately.
    FUN_0032536c_scene_module(3);

    sceneScript_.FUN_0025b728_run_start(environment, scriptTrace_);
    // FUN_0025B728's tail: request bit 4 asks for a fade-in on arrival, which
    // the arrival save prompt puts off until it is answered.
    if ((DAT_003551ec_sceneRequest_ & 4u) != 0 &&
        DAT_00354d2c_gameMode_ !=
            static_cast<std::uint32_t>(orphen::ported::scene::kGameModeArrivalSavePrompt))
    {
      sceneScript_.FUN_0025d380_start_fade_in(DAT_00571dc0_screenFade_, 0x0C);
    }

    applySceneEnvironment();
    reportSceneEnvironment();

    // FUN_0022a418:372-375, right after the start entry has run and the lead is
    // wherever the scene put it.
    FUN_002582d0_build_follower_navmesh();

    advanceEntityAnimations(orphen::ported::kNominalFrameTicks);
    publishSceneObjectViews(orphen::ported::kNominalFrameTicks);

    std::cout << "[scr] script " << decoded.size() << " bytes, init 0x" << std::hex
              << sceneScript_.entryOffset(orphen::ported::script::SceneScriptEntry::Init)
              << " start 0x" << sceneScript_.entryOffset(orphen::ported::script::SceneScriptEntry::Start)
              << std::dec << ", spawned " << entityPool_.scriptSpawnedCount() << " entities\n";

    if (!initClean)
    {
      std::cout << "[scr] init halted: ";
      if (initHaltedOnUnimplemented)
      {
        std::cout << "unimplemented opcode 0x" << std::hex << initHaltOpcode
                  << " at 0x" << initHaltOffset << std::dec << '\n';
      }
      else
      {
        std::cout << "stream overran the blob\n";
      }
    }
    if (sceneScript_.lastRunOverran() || sceneScript_.lastRunHaltedOnUnimplemented())
    {
      std::cout << "[scr] start halted: ";
      if (sceneScript_.lastRunHaltedOnUnimplemented())
      {
        std::cout << "unimplemented opcode 0x" << std::hex << sceneScript_.lastHaltOpcode()
                  << " at 0x" << sceneScript_.lastHaltOffset() << std::dec << '\n';
      }
      else
      {
        std::cout << "stream overran the blob\n";
      }
    }
  }

  // A scene has no spawn point of its own: FUN_0022a418 copies whatever the
  // previous map's warp staged into DAT_00325340, and a cold boot has nothing.
  // The nearest thing the scene itself carries is a group 2 placement record.
  //
  // The evidence that these are markers rather than props: the init script
  // registers the lookup entry (id 1, type 0x55) and then runs 0x51 with group
  // 2, and FUN_0025eb48 explicitly breaks out without spawning when the looked
  // up type is 0x55. Type 0x55's descriptor is 0.1 by 0.1 with flags 0x400 --
  // too small to be an object. So group 2 records are authored positions that
  // deliberately produce no entity.
  //
  // Standing them in for the spawn point is an inference, and on s01_e024 it is
  // now a *disproven* one. An EE memory dump taken right after loading the map
  // from the debug menu has DAT_00325340 = (-3.25, -12.75) and pool slot 0 at
  // that position; the group 2 record is at (-5.5, -12). So this picks the wrong
  // spot by about 2.3 units.
  //
  // The real value is not derivable from anything the scene ships. It is not in
  // SLUS_200.11, and it is not in the SCR as a script coordinate pair (checked
  // for the 100000-scaled ints). FUN_0022b2c0 -- the only writer of
  // DAT_00325340 -- is called from opcodes 0x8B/0x8C alone, so the position is
  // authored by whatever *sends you here*: the previous map's warp, or the debug
  // menu's own map-select. A cold boot into a scene genuinely has nothing to
  // read, which is what FUN_0022a418 assumes.
  //
  // So this stays as the fallback, but it is a guess and the console says so.
  // Use --spawn for anything that needs to match the game.
  void PortRuntime::applySceneMarkerSpawn()
  {
    if (spawnOverride_.has_value())
    {
      return;
    }

    const auto *loadedMap = mapViewer_.loadedMap();
    if (loadedMap == nullptr)
    {
      return;
    }

    // FUN_0022A418:207-210. Bits 0x10 and 8 ask for the middle of this map's
    // floor marked with DAT_00355210, and turn into an ordinary staged spawn.
    if ((DAT_003551ec_sceneRequest_ & 0x18u) != 0)
    {
      if (const auto centre = FUN_0022b140_floor_centre(*loadedMap, DAT_00355210_arriveFloorMask_))
      {
        DAT_00325340_requestedSpawn_ = *centre;
        requestedSpawnFromSceneDefaults_ = false;
        DAT_003551ec_sceneRequest_ |= 1u;
      }
      else
      {
        // The original asserts (FUN_0026BFC0(0x34C0D8)).
        std::cerr << "[scene] no floor in this map carries terrain mask 0x" << std::hex
                  << DAT_00355210_arriveFloorMask_ << std::dec << '\n';
      }
    }

    // FUN_0022a418:212-214. Bit 0x2000 says "nothing staged a spawn for me",
    // and the answer is the incoming scene's own defaults block -- DAT_003253B4,
    // which FUN_0025b600 filled a few lines earlier. Only FUN_002000c0's boot
    // request and the debug map menu raise it.
    if ((DAT_003551ec_sceneRequest_ & 0x2000u) != 0 && sceneScript_.sceneSpawn().has_value())
    {
      DAT_00325340_requestedSpawn_ = sceneScript_.sceneSpawn();
      requestedSpawnFromSceneDefaults_ = true;
    }

    // FUN_0022a418:215-218. The staged spawn, whatever put it there.
    //
    // **This is how two doors lead into one scene.** Opcode 0x8C carries its own
    // coordinates and FUN_0022b2c0 forces bit 1 on with 0x2000 left clear, so
    // the warp's point survives the load. s01_e014's two doors ask for
    // (7.75, -2.5, 2.75) and (7.75, 2.5, 2.75); s01_e013's ask for
    // (9, 2.5, 5) and (9, -2.5, 5). The port used to ignore the staged point
    // entirely and take the scene's default every time, so both doors put the
    // player through the same one.
    if ((DAT_003551ec_sceneRequest_ & 1u) != 0 && DAT_00325340_requestedSpawn_.has_value())
    {
      standLeadAt(*loadedMap, *DAT_00325340_requestedSpawn_);
      spawnSourceLabel_ = requestedSpawnFromSceneDefaults_
                              ? "scene script (FUN_0025b600)"
                              : "the warp that sent us here (DAT_00325340)";
      return;
    }

    // No staged spawn and no defaults block. Not something the original has to
    // cope with -- it always arrives through one of the two bits above -- so
    // this is the port's own guess, and the console says so.
    for (const auto &record : loadedMap->DAT_003556e8_objectPlacements)
    {
      if (record.group != 2)
      {
        continue;
      }
      standLeadAt(*loadedMap, record.position);
      spawnSourceLabel_ = "group 2 placement record (a guess; see --spawn)";
      return;
    }
  }

  // FUN_0022B140: the mean of every corner of every collision primitive whose
  // terrain word shares a bit with `mask`. Four corners each, always -- a
  // triangle's repeated corner counts twice.
  std::optional<orphen::ported::psm2::Vec3> PortRuntime::FUN_0022b140_floor_centre(
      const orphen::ported::psm2::Psm2RuntimeState &map, std::uint32_t mask)
  {
    orphen::ported::psm2::Vec3 sum{};
    int corners = 0;
    for (const auto &record : map.DAT_003556b0_dRecords78)
    {
      if ((record.terrainFlags & mask) == 0)
      {
        continue;
      }
      for (const std::uint16_t index : record.vertexIndices)
      {
        ++corners;
        if (index < map.DAT_0035569c_sectionCRecords.size())
        {
          const auto &corner = map.DAT_0035569c_sectionCRecords[index].position;
          sum.x += corner.x;
          sum.y += corner.y;
          sum.z += corner.z;
        }
      }
    }
    if (corners == 0)
    {
      return std::nullopt;
    }
    const float count = static_cast<float>(corners);
    return orphen::ported::psm2::Vec3{sum.x / count, sum.y / count, sum.z / count};
  }

  // The placement half of FUN_0022a418:215-224, shared by both arms above.
  //
  // The facing is the part that is easy to miss: :188 saves DAT_0058BF0C (pool
  // slot 0's +0x5C) before FUN_00229c40 rebuilds the entity, and :220 puts it
  // back **only** when the request carries bit 0x80000. A door warp sends
  // flags 0, so the player really does arrive facing the entity record's
  // default and it is the destination's own script that turns them -- s01_e013
  // does it from an object script, one 0x77 on register 0x0D with 180 degrees.
  // DAT_0058C0A8 **is** pool slot 1's +0x20, so in the original every camera
  // write is a write to that entity and a script reads it back at once. The
  // port keeps the eye in the camera object, so each writer a script can reach
  // copies it across. s08_e011 and s08_e015 need it: their start entries aim
  // the camera with `entity_position(1, 2)` as its height, straight after the
  // load placed it, and a stale slot put the eye at height 0.
  void PortRuntime::publishCameraEntity()
  {
    auto &camera = entityPool_.slot(orphen::ported::entity::kCameraSlot);
    const auto &eye = fieldCamera_.DAT_0058c0a8_eye();
    camera.typeId00 = orphen::ported::entity::kCameraSlotType;
    camera.positionX20 = eye.x;
    camera.positionZ24 = eye.y;
    camera.positionY28 = eye.z;
    camera.groundHeight4c = orphen::ported::entity::kCameraSlotGroundHeight;
    camera.previousGroundHeight50 = orphen::ported::entity::kCameraSlotGroundHeight;
  }

  void PortRuntime::standLeadAt(const orphen::ported::psm2::Psm2RuntimeState &map,
                                const orphen::ported::psm2::Vec3 &position)
  {
    const float departingFacing = entityPool_.leadPlayer().facingRadians5c;
    leadPlayer_.resetToMap(map, position, /*keepPlacedHeight=*/true);
    if ((DAT_003551ec_sceneRequest_ & 0x80000u) != 0)
    {
      entityPool_.leadPlayer().facingRadians5c = departingFacing;
    }
    FUN_0022a418_stamp_lead_player_flags();
    mapViewer_.setLeadPlayerView(leadPlayer_.viewState());
  }

  // Resolves an entity's model and builds its bone palette for this frame.
  //
  // The column is entity +0xAC, which FUN_00225c90 walks along the animation's
  // timeline; the palette is FUN_0020c810's bone walk with FUN_0020d188's
  // filter, whose state lives in DAT_003ffe00_poseFilters_ and is why this
  // belongs to the simulation step rather than the draw.
  void PortRuntime::attachModel(SceneObjectView &view,
                                orphen::ported::entity::OriginalEntity &entity,
                                std::uint32_t frameTicks)
  {
    EntityModelBinding *binding = modelStore_.bindingForTypeId(entity.effectiveTypeId());
    if (binding == nullptr || binding->model == nullptr)
    {
      return;
    }
    view.model = binding->model;
    view.textureSlot = binding->textureSlot;
    view.poseColumn = entity.poseColumnAc;

    // FUN_0020C810 lines 209-211. The entity steps *its own* copy of the model's
    // UV animation script -- FUN_00229F88 gave it one of the record's four by
    // pool slot & 3 -- and then hands FUN_0020EEC0 the seven (u, v) pairs to
    // upload. The original gates this on entity +0x08 bit 3, which FUN_00229C40
    // raises for exactly the models whose header +0x40 is non-zero; asking the
    // binding is the same predicate one step earlier.
    //
    // Once per *drawn* entity, so two entities sharing a copy step it twice in
    // a frame. That is the original's behaviour, not an accident of this port:
    // four copies exist to spread instances out, not to give each its own.
    if (binding->hasUvAnimation())
    {
      auto &tracks = binding->uvAnimation[view.slot & 3u];
      orphen::ported::psm2::FUN_00225940_step_uv_animation(tracks, frameTicks);
      for (std::size_t slot = 0; slot < view.uvAnimationOffsets.size(); ++slot)
      {
        view.uvAnimationOffsets[slot] = orphen::ported::psm2::uvOffsetForMaterialByte9(
            tracks, static_cast<std::uint8_t>(slot + 1u));
      }
    }

    orphen::ported::model::PoseFilterInputs inputs;
    // FUN_0020d378 line 51 takes the blend ratio straight off entity +0x13C.
    inputs.blendRatio1c8 = entity.animationBlend13c;
    inputs.smoothRate1cc = orphen::ported::model::FUN_0020c810_smoothing_rate(
        *binding->model, binding->model->blob, entity.animationA0);
    inputs.frameTicks = frameTicks;

    // FUN_0020c810 lines 120-128. Bit 0x10 of entity +0x08 means the entity was
    // not drawn last frame, so there is no previous pose worth easing out of:
    // both the smoothing and the override countdown snap, and the bit is
    // consumed. Otherwise the smoothing is gated on bit 0x200 alone.
    if ((entity.halfword08 & 0x0010) != 0)
    {
      inputs.skipSmoothing1fe = true;
      inputs.wasCulled1fd = true;
      entity.halfword08 = static_cast<std::uint16_t>(entity.halfword08 & 0xFFEFu);
    }
    else
    {
      inputs.skipSmoothing1fe = (entity.halfword08 & 0x0200) != 0;
    }

    // FUN_0020cdc0's branch on +0x192. An attached entity's +0x20..+0x28 is a
    // bone-local offset rather than a world position, so it never reaches the
    // standalone path -- feeding it there would put the bandana 8 cm above the
    // world origin.
    orphen::ported::model::Matrix4 root;
    if (entity.parentSlot192 >= 0 && entity.attachBone194 < 0)
    {
      const std::size_t parentSlot = static_cast<std::size_t>(entity.parentSlot192);
      const auto &parent = entityPool_.slot(parentSlot);
      root = orphen::ported::model::FUN_0020cdc0_attached_root(
          DAT_00357e00_bonePalettes_[parentSlot],
          static_cast<std::size_t>(-static_cast<int>(entity.attachBone194)),
          {view.position.x, view.position.y, view.position.z},
          {parent.positionX20, parent.positionZ24, parent.positionY28 + parent.height58 * 0.5f},
          view.facingRadians, view.rotationX154, view.rotationY158, view.scale, view.scaleZ150);
    }
    else if (entity.parentSlot192 >= 0)
    {
      // FUN_0020cdc0's third branch, the rigid one. This is a character's head:
      // opcode 0x140/0x141 hangs a head model off the neck bone and hides the
      // body's own head bones, and the face animation rides on the head entity.
      // The parent has already been through this pass, because
      // publishSceneObjectViews runs FUN_0020c5a8's deferral queue and defers
      // any slot whose parent has not been posed yet.
      const std::size_t parentSlot = static_cast<std::size_t>(entity.parentSlot192);
      root = orphen::ported::model::FUN_0020cdc0_rigid_attached_root(
          DAT_00357e00_bonePalettes_[parentSlot],
          static_cast<std::size_t>(entity.attachBone194),
          {view.position.x, view.position.y, view.position.z}, view.facingRadians,
          view.rotationX154, view.rotationY158, view.scale, view.scaleZ150);
    }
    else
    {
      // The first branch. A body easing up a step is drawn from +0x2C, not +0x28.
      root = orphen::ported::model::FUN_0020cdc0_entity_root(
          {view.position.x, view.position.y,
           orphen::ported::entity::FUN_0020cdc0_drawn_height(entity)},
          view.facingRadians,
          view.rotationX154, view.rotationY158, view.scale, view.scaleZ150);
    }

    // Row 3 of the root matrix, which for an attached entity is the bone point
    // rather than anything in +0x20..+0x28.
    view.worldOrigin = {root[12], root[13], root[14]};

    view.bonePalette = orphen::ported::model::FUN_0020d618_build_palette(
        *binding->model, binding->model->blob, entity.poseColumnAc, root,
        DAT_003ffe00_poseFilters_[view.slot], inputs,
        &DAT_004a7e00_boneOverrides_[view.slot]);
    // 0x00357E00 + slot * 0xA80. Kept past the frame so an attached entity, and
    // the rope simulation behind it, can read the bone it rides. This is the
    // *unhidden* palette, the way the original's bank is: FUN_0020eec0 applies
    // +0x168 on the way to VU1, not on the way into the bank, which is what lets
    // a replacement head ride a bone the same opcode just hid.
    DAT_00357e00_bonePalettes_[view.slot] = view.bonePalette;
    orphen::ported::model::FUN_0020eec0_apply_hidden_bones(
        view.bonePalette, &DAT_004a7e00_boneOverrides_[view.slot]);

    // The same +0x168 bytes the draw needs, because a zero matrix alone does
    // not make a primitive disappear off the GS. See SceneObjectView::hiddenBones.
    const auto &mode168 = DAT_004a7e00_boneOverrides_[view.slot].mode168;
    for (std::size_t bone = 0; bone < view.bonePalette.size(); ++bone)
    {
      if (bone < mode168.size() && mode168[bone] < 0)
      {
        view.hiddenBones.assign(view.bonePalette.size(), 0);
        break;
      }
    }
    if (!view.hiddenBones.empty())
    {
      for (std::size_t bone = 0; bone < view.hiddenBones.size(); ++bone)
      {
        view.hiddenBones[bone] = (bone < mode168.size() && mode168[bone] < 0) ? 1u : 0u;
      }
    }
  }

  // FUN_00225c90 for every entity that has a model, run before the views are
  // published so the pose column the renderer reads is this frame's.
  void PortRuntime::advanceEntityAnimations(std::uint32_t frameTicks, bool leadOnly)
  {
    const auto step = [&](orphen::ported::entity::OriginalEntity &entity) {
      const EntityModelBinding *binding = modelStore_.bindingForTypeId(entity.effectiveTypeId());
      if (binding == nullptr || binding->model == nullptr)
      {
        return;
      }
      orphen::ported::model::FUN_00225c90_advance_animation(entity, *binding->model, frameTicks);
    };

    step(entityPool_.leadPlayer());
    if (leadOnly)
    {
      return;
    }
    entityPool_.forEachActiveMutable(
        [&](std::size_t slot, orphen::ported::entity::OriginalEntity &entity) {
          if (entityPool_.status(slot) != orphen::ported::entity::SlotStatus::ScriptSpawned)
          {
            return;
          }
          step(entity);
        });
  }

  // FUN_00228e28's cue table and FUN_00205118's three banks. Both are optional:
  // a disc root without SND.BIN still runs, it just reports every cue as
  // "bank not loaded" rather than playing it.
  void PortRuntime::loadSoundData()
  {
    if (discRoot_.empty())
    {
      return;
    }

    orphen::harness::FlatBinArchive scr;
    if (scr.open(discRoot_ / "SCR.BIN"))
    {
      const std::vector<std::uint8_t> resource = scr.decode(kScrSoundCueResource);
      if (resource.empty() || !soundEngine_.FUN_00228e28_load_cue_table(resource))
      {
        std::cout << "[snd] SCR.BIN resource " << kScrSoundCueResource
                  << " unreadable: " << soundEngine_.diagnostic() << '\n';
      }
      // The same resource carries the three music category tables; FUN_00228e28
      // builds both out of it in one pass.
      else if (!soundEngine_.loadMusicTables(resource))
      {
        std::cout << "[snd] music tables unreadable: " << soundEngine_.diagnostic() << '\n';
      }
    }

    orphen::harness::FlatBinArchive snd;
    if (!snd.open(discRoot_ / "SND.BIN"))
    {
      std::cout << "[snd] SND.BIN missing from the disc root -- cues resolve but stay silent\n";
      return;
    }
    for (std::size_t bank = 0; bank < orphen::ported::sound::kBankCount; ++bank)
    {
      // SND resources are stored uncompressed; see FlatBinArchive::raw.
      const std::vector<std::uint8_t> resource =
          snd.raw(orphen::ported::sound::kBootBankResources[bank]);
      if (resource.empty() || !soundEngine_.FUN_00205310_load_bank(bank, resource))
      {
        std::cout << "[snd] bank " << bank << " (SND.BIN resource "
                  << orphen::ported::sound::kBootBankResources[bank]
                  << ") did not load: " << soundEngine_.diagnostic() << '\n';
      }
    }
  }

  // FUN_0025b2f0, FUN_00206680 and FUN_00206840 together: the scene's own music.
  //
  // FUN_0025b2f0 copies 16 bytes -- eight u16 requests -- from the scene script
  // header's word 10 into DAT_0031e678. FUN_00206840 then walks them: slot i
  // draws from music category min(i, 2), the low 15 bits index that category's
  // table, and bit 15 means "and start it now". Everything else is loaded ready
  // for a later opcode 0x129 to play.
  //
  // In s01_e012 slot 2 is 0x801A: category 2, index 26, play -- SND.BIN resource
  // 112, whose sequence is a single held note between a pair of loop markers.
  // That is the wind that runs under the whole scene.
  //
  // **A slot asking for the piece it already holds keeps it, still playing.** The
  // first slot that differs costs every later one its bank as well, because
  // FUN_00205938 tears the banks down from that slot upward. The port loads
  // between two frames, so a slot that is replaced is cut where the original
  // spends the load fading it out.
  void PortRuntime::startSceneMusic()
  {
    if (discRoot_.empty() || !sceneScript_.loaded())
    {
      return;
    }

    const std::uint32_t table = sceneScript_.headerWord(10);
    const std::span<const std::uint8_t> blob = sceneScript_.blob();
    if (table == 0 || table + kSceneMusicRequests * 2 > blob.size())
    {
      return;
    }

    // Both halves leave the music alone for s12_e001, the island map.
    if (DAT_003551f4_sceneSection_ == 0xC && DAT_003551f0_sceneEntry_ == 1)
    {
      return;
    }

    std::array<std::uint16_t, kSceneMusicRequests> DAT_0031e678_requests{};
    std::array<std::uint16_t, kSceneMusicRequests> DAT_00356a18_held{};
    for (std::size_t slot = 0; slot < kSceneMusicRequests; ++slot)
    {
      const std::size_t at = table + slot * 2;
      DAT_0031e678_requests[slot] = static_cast<std::uint16_t>(blob[at] | (blob[at + 1] << 8));
      DAT_00356a18_held[slot] = static_cast<std::uint16_t>(soundEngine_.slotRequestIndex(slot) & 0x7FFF);
    }

    // FUN_00206680. 999 is the original's "load this one again".
    constexpr std::uint16_t kReload = 999;
    constexpr int kFaderFull = orphen::ported::sound::SequencePlayer::kFaderFull;
    for (std::size_t slot = 0; slot < kSceneMusicRequests; ++slot)
    {
      const auto index = static_cast<std::uint16_t>(DAT_0031e678_requests[slot] & 0x7FFF);
      if (index == DAT_00356a18_held[slot])
      {
        // Bit 0 of the depth: a piece that starts over in every scene.
        const auto *record =
            soundEngine_.musicRecord(orphen::ported::sound::musicCategoryForSlot(slot), index);
        if (record != nullptr && (record->reverbDepth & 1u) != 0)
        {
          DAT_00356a18_held[slot] = kReload;
        }
        else if (DAT_0031e678_requests[slot] > 0x8000)
        {
          if (soundEngine_.slotState(slot) == 2 && soundEngine_.slotFader(slot) < kFaderFull)
          {
            soundEngine_.FUN_002063c8_ramp_up_slot(slot, 0x14, kFaderFull);
          }
          continue;
        }
      }
      soundEngine_.FUN_00206260_ramp_down_slot(slot, 0xC, 0);
      if (index != DAT_00356a18_held[slot])
      {
        for (std::size_t later = slot + 1; later < kSceneMusicRequests; ++later)
        {
          if (DAT_00356a18_held[later] != 0)
          {
            DAT_00356a18_held[later] = kReload;
          }
        }
      }
    }

    orphen::harness::FlatBinArchive snd;
    const bool haveArchive = snd.open(discRoot_ / "SND.BIN");

    // FUN_00206840.
    for (std::size_t slot = 0; slot < kSceneMusicRequests; ++slot)
    {
      const std::uint16_t request = DAT_0031e678_requests[slot];
      const auto index = static_cast<std::uint16_t>(request & 0x7FFF);
      const bool autoPlay = (request & 0x8000) != 0;
      const std::size_t category = orphen::ported::sound::musicCategoryForSlot(slot);

      orphen::ported::sound::SoundEngine::MusicSlotLog log;
      log.slot = slot;
      log.category = category;
      log.request = request;
      log.index = index;
      log.autoPlayed = autoPlay;

      // DAT_00356a18. FUN_00205778 searches these to resolve a cue's
      // alternate bank, so it has to be recorded even for a slot that fails to
      // load -- and before that failure can `continue` past it.
      soundEngine_.setSlotRequestIndex(slot, index);

      const auto *record = soundEngine_.musicRecord(category, index);
      if (record == nullptr)
      {
        // FUN_0025b2f0:18 treats this as fatal; here it is worth reporting and
        // carrying on, because it means the tables did not parse.
        log.outcome = "no such music record";
        soundEngine_.logMusicSlot(log);
        continue;
      }
      log.sndResource = record->sndResource;
      log.volume = record->volume;

      if (index == DAT_00356a18_held[slot])
      {
        if (index == 0)
        {
          log.outcome = "empty";
          soundEngine_.logMusicSlot(log);
          continue;
        }
        soundEngine_.setSlotBaseVolume(slot, record->volume);
        const bool wasPlaying = soundEngine_.slotPlaying(slot);
        if (autoPlay)
        {
          soundEngine_.FUN_00205d90_play_slot(slot, kFaderFull);
        }
        log.outcome = !autoPlay ? "kept" : wasPlaying ? "kept playing" : "kept, started";
        soundEngine_.logMusicSlot(log);
        continue;
      }
      // Record 0 is "nothing": FUN_00205938 empties the slot and stops there.
      soundEngine_.unloadSlot(slot, index != 0);
      std::fill(DAT_00356a18_held.begin() + static_cast<std::ptrdiff_t>(slot) + 1,
                DAT_00356a18_held.end(), std::uint16_t{0});
      if (index == 0)
      {
        log.outcome = "emptied";
        soundEngine_.logMusicSlot(log);
        continue;
      }

      if (!haveArchive)
      {
        log.outcome = "SND.BIN missing";
        soundEngine_.logMusicSlot(log);
        continue;
      }

      // SND resources are stored uncompressed; see FlatBinArchive::raw.
      const std::vector<std::uint8_t> resource = snd.raw(record->sndResource);
      if (resource.empty())
      {
        log.outcome = "resource unreadable";
        soundEngine_.logMusicSlot(log);
        continue;
      }
      if (!soundEngine_.FUN_00205938_load_slot(slot, record->sndResource, record->volume,
                                               resource, record->reverbType,
                                               record->reverbDepth))
      {
        // A bank whose section 2 is "NSEQ" carries no sequence at all. That is
        // normal for a sound-effect bank and not an error.
        log.outcome = soundEngine_.slotHasSequence(slot) ? "bank unreadable" : "no sequence";
        soundEngine_.logMusicSlot(log);
        continue;
      }

      if (autoPlay)
      {
        // FUN_00206840:53 passes 1000 -- the fader wide open on the record's own
        // volume.
        soundEngine_.FUN_00205d90_play_slot(
            slot, orphen::ported::sound::SequencePlayer::kFaderFull);
        log.outcome = "loaded and playing";
      }
      else
      {
        log.outcome = "loaded";
      }
      soundEngine_.logMusicSlot(log);
    }
  }

  // FUN_00205938 on its own, for a slot the scene has already filled. The
  // original tears the old bank down first (its loop from slot index 10 back to
  // the one asked for) and then loads the record; SoundEngine::load_slot already
  // replaces a slot wholesale, so the teardown is implicit.
  //
  // `playNow` is FUN_00205938's third argument: the death passes 0, so the
  // sequence sits loaded and stopped until FUN_002063C8 starts it.
  bool PortRuntime::FUN_00205938_load_music_slot(std::size_t slot, std::uint16_t index,
                                                 bool playNow)
  {
    if (discRoot_.empty() || slot >= orphen::ported::sound::kMusicSlotCount)
    {
      return false;
    }

    const std::size_t category = orphen::ported::sound::musicCategoryForSlot(slot);
    const auto *record = soundEngine_.musicRecord(category, index);
    if (record == nullptr)
    {
      return false;
    }

    orphen::harness::FlatBinArchive snd;
    if (!snd.open(discRoot_ / "SND.BIN"))
    {
      return false;
    }
    const std::vector<std::uint8_t> resource = snd.raw(record->sndResource);
    if (resource.empty())
    {
      return false;
    }

    orphen::ported::sound::SoundEngine::MusicSlotLog log;
    log.slot = slot;
    log.category = category;
    log.request = index;
    log.index = index;
    log.sndResource = record->sndResource;
    log.volume = record->volume;
    log.autoPlayed = playNow;

    soundEngine_.setSlotRequestIndex(slot, index);
    if (!soundEngine_.FUN_00205938_load_slot(slot, record->sndResource, record->volume, resource,
                                             record->reverbType, record->reverbDepth))
    {
      log.outcome = soundEngine_.slotHasSequence(slot) ? "bank unreadable" : "no sequence";
      soundEngine_.logMusicSlot(log);
      return false;
    }

    if (playNow)
    {
      soundEngine_.FUN_00205d90_play_slot(slot,
                                          orphen::ported::sound::SequencePlayer::kFaderFull);
      log.outcome = "reloaded and playing";
    }
    else
    {
      log.outcome = "reloaded";
    }
    soundEngine_.logMusicSlot(log);
    return true;
  }

  // FUN_00221b90's table, without which a line of dialogue has no length. Tried
  // in the order the data is most trustworthy: the real file first, then an EE
  // dump, which holds the same table because the game loads it at boot.
  //
  // VOICE.BIN is 142 MiB and is usually the archive people leave behind when
  // they pull the disc apart; the table inside it is 13 KB. Falling back to a
  // dump means a repo with no VOICE.BIN still gets exact cutscene timing, and
  // only loses the audio -- which is not played yet in any case.
  void PortRuntime::loadVoiceIndex(const PortRuntimeConfig &config)
  {
    std::vector<std::filesystem::path> candidates;
    if (!config.voiceIndexPath.empty())
    {
      candidates.push_back(config.voiceIndexPath);
    }
    else if (!discRoot_.empty())
    {
      candidates.push_back(discRoot_ / "VOICE.BIN");
      candidates.push_back(discRoot_ / "eeMemory.bin");
      candidates.push_back(discRoot_ / "s01_e24.bin");
    }

    for (const std::filesystem::path &candidate : candidates)
    {
      if (!std::filesystem::exists(candidate))
      {
        continue;
      }
      const bool ok = voiceIndex_.loadFromVoiceBin(candidate) || voiceIndex_.loadFromEeDump(candidate);
      if (!ok)
      {
        std::cout << "[voice] " << candidate.filename().string()
                  << " holds no readable voice table\n";
        continue;
      }
      std::cout << "[voice] " << voiceIndex_.FUN_00221c40_entryCount() << " clips from "
                << voiceIndex_.source() << " at " << orphen::ported::sound::kVoiceSampleRate
                << " Hz\n";
      if (!voiceIndex_.diagnostic().empty())
      {
        std::cout << "[voice] " << voiceIndex_.diagnostic() << '\n';
      }
      break;
    }

    if (!voiceIndex_.valid())
    {
      std::cout << "[voice] no voice table found -- dialogue holds fall back to a "
                   "per-character estimate\n";
    }
    else if (!voiceIndex_.hasAudio())
    {
      std::cout << "[voice] lengths only; VOICE.BIN itself is needed to hear a line\n";
    }
    dialogueStream_.setVoiceIndex(&voiceIndex_);
    dialogueStream_.setVoiceCache(DAT_00356480_voiceBankCache_);
    // FUN_00267D38(cue, 0): a null entity is the non-positional path, so a menu
    // cue plays flat at full pan rather than at the player.
    dialogueStream_.setCueSink([this](int cue)
                               { soundEngine_.FUN_00267d38_play_flat(static_cast<std::uint16_t>(cue)); });
    voiceAudioEnabled_ = config.audio || !config.soundDumpPath.empty();
    soundEngine_.setMusicSolo(config.musicSolo);
    soundEngine_.setReverbDisabled(config.noReverb);
    if (config.noSubprocDisplay)
    {
      DAT_003555dd_debugDisplay_ &=
          static_cast<std::uint8_t>(~orphen::ported::script::ScriptEnvironment::kSubprocDisplayBit);
    }
  }

  namespace
  {
    // FUN_0020c5a8's *first* pass, the one that decides which pool slots even
    // become draw candidates:
    //
    //   if ((char)(&DAT_005a96b0)[slot] < 1)      -> 0xff, not drawn
    //   else if ((puVar11[1] & 0x200) == 0)       -> enqueued
    //   else                                      -> 0xff, not drawn
    //
    // `puVar11` walks the pool as `undefined2*` with a 0xEC-halfword stride, so
    // `puVar11[1]` is the halfword at **+0x02** -- descriptorFlags02, seeded
    // from type descriptor +0x04. Bit 0x200 means "never submit this entity's
    // model".
    //
    // The port had only the second pass's +0x08 bit 0 test, so every slot the
    // descriptors mark undrawable was being drawn. In s01_e012 that is a stack
    // of effect and reserve entities parked at the world origin, which the
    // Dortin/Volcan shot looks straight through.
    //
    // Unlike the +0x08 path this raises no bit: the skip happens before the
    // pass that maintains +0x08, so a 0x200 slot simply never appears.
    bool FUN_0020c5a8_isUndrawable(const orphen::ported::entity::OriginalEntity &entity)
    {
      return (entity.descriptorFlags02 & 0x0200u) != 0;
    }

    // FUN_0020c5a8:66-99, the +0x08 bit 0 branch. A hidden slot gets three
    // writes and **no status byte**, which is the part that matters: the
    // original leaves it on 0 ("queued"), so every child of it keeps deferring
    // and is never drawn. Writing 1 here instead would publish the children of
    // something that is not on screen.
    //
    // The `+0xB0 = 0` the original also does is the pose blend's "no previous
    // column" -- FUN_0020e840:60 reads it beside +0xAA -- which the port's pose
    // filter tracks in its own state, so there is no field to write here.
    void FUN_0020c5a8_hide(orphen::ported::entity::OriginalEntity &entity)
    {
      entity.collisionFlags0c &= 0xFFFFCFFFu;
      entity.halfword08 = static_cast<std::uint16_t>(entity.halfword08 | 0x0010u);
    }
  } // namespace

  namespace
  {
    // FUN_0020C810:40-72 and :150-178, the exits an unattached entity can take
    // before it is drawn: a sphere against the near plane, the draw distance
    // and a fixed 90-degree frustum, then the fade as it closes on the eye.
    //
    // Not here: the second depth fade a scene with background models gets
    // (DAT_00345A1C), which only moves the far limit in by a fraction of a
    // unit, and any +0x140 a behaviour resizes. This is only asked about the
    // lead, whose sphere is the one FUN_00229C40 gives every entity.
    bool FUN_0020c810_passesCull(const orphen::ported::entity::OriginalEntity &entity,
                                 const orphen::ported::render::ViewProjection &camera,
                                 float drawDistance)
    {
      const auto at = camera.toViewSpace(
          orphen::ported::psm2::Vec3{entity.positionX20, entity.positionZ24, entity.positionY28});
      if ((entity.halfword08 & 0x80u) == 0)
      {
        // +0x140. +0x144, which it is compared with, starts at -0.2.
        const float radius = entity.drawReachWritten
                                 ? std::max(entity.drawReach140, entity.drawReach144)
                                 : entity.radius54 * 1.5f + 0.30000001192092896f;
        const float reach = radius + at.z;
        const float far = drawDistance > 32.0f ? 32.0f : drawDistance;
        if (at.z < 0.30000001192092896f - radius || far + radius < at.z || reach < at.x ||
            reach < at.y || at.x < -reach || at.y < -reach)
        {
          return false;
        }
      }
      const float clearance = at.z - entity.radius54;
      return !(clearance < 0.9000000357627869f && (entity.halfword08 & 0x180u) == 0 &&
               128.0f - (0.9000000357627869f - clearance) * 213.3333282470703f < 3.0f);
    }

    // FUN_0020C810:141-172, workspace +0x1FC: +0x134, where 0 means solid, held
    // down as the entity closes on the eye. The background-model far fade is
    // missing here for the same reason as above.
    std::uint8_t FUN_0020c810_opacity(const orphen::ported::entity::OriginalEntity &entity,
                                      const orphen::ported::render::ViewProjection &camera)
    {
      std::uint8_t opacity = entity.fadeLevel134 == 0 ? 0x80 : entity.fadeLevel134;
      const auto at = camera.toViewSpace(
          orphen::ported::psm2::Vec3{entity.positionX20, entity.positionZ24, entity.positionY28});
      const float clearance = at.z - entity.radius54;
      if (clearance < 0.9000000357627869f && (entity.halfword08 & 0x180u) == 0)
      {
        const float near = 128.0f - (0.9000000357627869f - clearance) * 213.3333282470703f;
        const auto held = static_cast<std::uint8_t>(near < 0.0f ? 0.0f : (near > 127.0f ? 128.0f : near));
        opacity = std::min(opacity, held);
      }
      return opacity;
    }
  } // namespace

  void PortRuntime::publishSceneObjectViews(std::uint32_t frameTicks)
  {
    SceneObjectViewList views;

    // Slot 0 is not in forEachActive's range, and the lead player had no model
    // for the same reason it has no entry in the actor report. FUN_0020c5a8
    // walks all 256 slots; this list is what stands in for that walk, so the
    // lead player belongs in it.
    //
    // **Slot 0 must be posed before the walk**, because slot 4 -- the bandana --
    // reads slot 0's palette out of DAT_00357e00_bonePalettes_ to find the
    // neck, and this is the pass that writes it. That is a port detail; in the
    // original slot 0 is simply the first entry the first pass queues, so it is
    // posed first anyway. What it must *not* do is skip the status array -- see
    // the branches below.
    constexpr std::uint8_t kNotQueued = 0xFF;
    constexpr std::uint8_t kQueued = 0;
    constexpr std::uint8_t kPosed = 1;
    std::array<std::uint8_t, orphen::ported::entity::kEntitySlotCount> drawStatus;
    drawStatus.fill(kNotQueued);

    {
      auto &lead = entityPool_.leadPlayer();
      SceneObjectView view;
      view.slot = 0;
      view.typeId = lead.typeId00;
      view.modelIndex = lead.modelIndex;
      view.position = {lead.positionX20, lead.positionZ24, lead.positionY28};
      view.worldOrigin = view.position;
      view.facingRadians = lead.facingRadians5c;
      view.radius = lead.radius54;
      view.height = lead.height58;
      view.groundHeight = lead.groundHeight4c;
      view.descriptorResolved = lead.modelIndex >= 0;
      view.fadeLevel = lead.fadeLevel134;
      view.fadeColor138 = lead.fadeColor138;
      view.depthBias133 = lead.depthBias133;
      view.overlayBucket08_40 = (lead.halfword08 & 0x40u) != 0;
      view.scale = lead.scale14c;
      view.scaleZ150 = lead.scaleZ150;
      view.rotationX154 = lead.rotationX154;
      view.rotationY158 = lead.rotationY158;
      view.drawDebugBox = false;
      view.hurtOffset110 = {lead.hitVolumeOffset110[0], lead.hitVolumeOffset110[1],
                            lead.hitVolumeOffset110[2]};
      view.hurtRadius11c = lead.hitVolumeRadius11c;
      view.hurtHeight120 = lead.hitVolumeHeight120;
      view.unhittable04_10 = (lead.halfword04 & 0x10u) != 0;
      // The palette is built either way: slot 4, the bandana, reads slot 0's to
      // find the neck, and FUN_0020c5a8's hidden test is a *draw* skip -- the
      // pose work has already happened by then.
      attachModel(view, lead, frameTicks);
      if (FUN_0020c5a8_isUndrawable(lead))
      {
        // No +0x08 bit 0x10 here: the 0x200 skip happens in the first pass,
        // before the pass that raises it. See FUN_0020c5a8_isUndrawable.
        //
        // **And slot 0 keeps that status**, which is the whole point of writing
        // it down rather than assuming. FUN_0020c5a8 gives the lead no special
        // treatment: it is queue entry 0 like anything else, and a child whose
        // parent reads 0xFF is dropped with it. Slot 4 is such a child. When
        // the doorway scene swaps Orphen for the close-up rig it hides the
        // field model by ORing 0x200 into its +0x02 -- and the port, which
        // pinned slot 0 to `kPosed`, went on drawing the bandana alone in the
        // doorway for the rest of the cutscene.
        drawStatus[0] = kNotQueued;
      }
      else if ((lead.halfword08 & 1) != 0)
      {
        FUN_0020c5a8_hide(lead);
        // The original's `& 1` branch never writes the status byte, so the slot
        // stays *queued* -- children keep deferring against it until the byte
        // counter wraps and the walk ends. Not drawn, by a different route.
        drawStatus[0] = kQueued;
      }
      else
      {
        // LAB_0020c73c, on the way into FUN_0020c810.
        lead.collisionFlags0c &= 0xFFFFCFFFu;
        // And FUN_0020C810:0x0020CB18's latch, which the lead used to go
        // without: the s14_e024 boss parks Orphen on every frame it is down.
        if (FUN_0020c810_passesCull(lead, renderCamera_, mapViewer_.drawDistance()))
        {
          lead.collisionFlags0c |= 0x3000u;
          castShadow(view, lead);
          views.push_back(view);
        }
        else
        {
          FUN_0020c5a8_hide(lead); // LAB_0020C9AC, as for any other slot
        }
        drawStatus[0] = kPosed;
      }
    }

    // **FUN_0020c5a8's deferral queue**, which the port used to do without.
    //
    // The original does not walk the pool in slot order. Its first pass fills a
    // work queue with every live slot whose +0x02 bit 0x200 is clear and marks
    // each 0 ("queued"); every other slot is marked 0xFF. The second pass then
    // walks that queue *while it grows*:
    //
    //   parent < 0                  -> pose and draw, mark 1
    //   status[parent] == 0         -> push this slot on the back and move on
    //   status[parent] == 1         -> pose and draw, mark 1
    //   status[parent] == 0xFF      -> neither; the slot is dropped this frame
    //
    // so a child whose parent has not been posed yet is deferred until it has.
    // Slot order happens to be right for the head-on-neck attachments in
    // s01_e012's opening, which is why ascending order held up this long, but it
    // is wrong the moment a parent sits above its child. FUN_002d2f40 does
    // exactly that: it allocates the head (0x27) *before* the body (0x26), so
    // the head takes the lower slot and was being posed against a palette its
    // parent had not built yet -- falling back to the parent's own +0x20, which
    // for a bone-local attachment is (0, 0, 0). That is the close-up head
    // sitting at the world origin.
    std::vector<std::size_t> queue;
    queue.reserve(orphen::ported::entity::kEntitySlotCount);
    entityPool_.forEachActiveMutable(
        [&](std::size_t slot, orphen::ported::entity::OriginalEntity &entity)
        {
          // FUN_0020C5A8:44 queues a slot only when its DAT_005A96B0 byte is
          // above zero, the same signed test FUN_00239CE0 ticks on. A slot
          // FUN_00244B40 has parked (-1) is skipped here, not merely untouched
          // by its behaviour.
          if (entityPool_.status(slot) != orphen::ported::entity::SlotStatus::ScriptSpawned)
          {
            return;
          }
          if (FUN_0020c5a8_isUndrawable(entity))
          {
            return;
          }
          drawStatus[slot] = kQueued;
          queue.push_back(slot);
        });

    for (std::size_t cursor = 0; cursor < queue.size(); ++cursor)
    {
      const std::size_t slot = queue[cursor];
      auto &entity = entityPool_.slot(slot);

      // FUN_0020c5a8:66. The hidden test is the outer `if`, ahead of the parent
      // logic, and it leaves the status byte alone -- so this has to happen
      // here rather than inside the publish helper, where the loop was writing
      // "posed" over it afterwards. That is what put slot 61, the sack bound to
      // Dortin's hand, in the middle of s01_e012 at the world origin while its
      // parent was hidden.
      if ((entity.halfword08 & 1) != 0)
      {
        FUN_0020c5a8_hide(entity);
        continue;
      }

      // The parent test comes before everything else the original does per
      // slot, because a deferred slot must not be hidden or drawn yet.
      const std::int16_t parent = entity.parentSlot192;
      if (parent >= 0)
      {
        const std::uint8_t parentStatus = drawStatus[static_cast<std::size_t>(parent)];
        if (parentStatus == kQueued)
        {
          // Defer: the original pushes the slot on the back of the same queue.
          // Guarded against a parent cycle, which the original's byte-sized
          // queue length would simply wrap through.
          if (queue.size() < queue.capacity())
          {
            queue.push_back(slot);
          }
          continue;
        }
        if (parentStatus == kNotQueued)
        {
          // The parent is not drawable this frame, so neither branch of the
          // original fires and the child is dropped with it.
          continue;
        }
      }

      publishOneSceneObjectView(views, slot, entity, frameTicks);
      drawStatus[slot] = kPosed;
    }

    mapViewer_.setSceneObjectViews(std::move(views));
    mapViewer_.setTextureSlotCache(&modelStore_.textureSlots());

    // FUN_0020f3e0, the second pass. It runs off the same poses this one just
    // published, so it belongs here rather than beside the draw.
    publishSpriteQuads(frameTicks);

    // FUN_0020C290, the last call in the same draw block. It is published here
    // rather than stepped with the effect pools because it reads nothing but
    // the camera, and the camera is not final until FUN_00216AA0 has run.
    FUN_0020c290_publish_background_quads(frameTicks);
  }

  // FUN_0020f3e0: the *other* pass over the pool, for the entities
  // FUN_0020c5a8 refused.
  //
  // Its guards are the mirror image of the first pass's -- a live type id,
  // +0x02 bit 0x200 **set**, and +0x08 bit 0 clear -- so between them the two
  // passes partition all 256 slots. It also clears +0x0C bit 0x1000 on the way
  // in, which FUN_0020f510 sets back on anything it actually submits; nothing
  // else reads that bit, so it is a "was drawn this frame" latch.
  //
  // Ordering is the pool's, not a depth sort. The original submits into a
  // depth-bucketed display list at the tail of FUN_0020f510 rather than sorting
  // here, and this port leans on the depth buffer plus back-to-front within a
  // strip instead -- which is the same answer for the additive sprites that are
  // all this scene has.
  void PortRuntime::publishSpriteQuads(std::uint32_t frameTicks)
  {
    std::vector<orphen::ported::render::SpriteQuad> quads;
    const auto &viewProjection = renderCamera_;

    // FUN_0020f3e0:0x0020f42c stages `max(DAT_0035566c, DAT_00355670)` per
    // channel, reversed -- the scene ambient against light 0's colour. Both are
    // GS bytes where 0x80 is 1.0, and the port keeps them as floats in the same
    // units, so they scale back by 128.
    const auto &lighting = mapViewer_.sceneLighting();
    std::uint8_t ambient[3];
    for (int channel = 0; channel < 3; ++channel)
    {
      const float ambientChannel = lighting.ambient[channel];
      const float lightChannel = lighting.lightColour[0][channel];
      const float best = ambientChannel > lightChannel ? ambientChannel : lightChannel;
      // SceneLighting::unpack keeps the raw GS bytes, so this is already in the
      // units FUN_0020f510 averages in.
      const int level = static_cast<int>(best);
      ambient[channel] = static_cast<std::uint8_t>(level < 0 ? 0 : (level > 0xFF ? 0xFF : level));
    }

    entityPool_.forEachActiveMutable(
        [&](std::size_t slot, orphen::ported::entity::OriginalEntity &entity)
        {
          if (entity.typeId00 == 0 || (entity.descriptorFlags02 & 0x0200u) == 0 ||
              (entity.halfword08 & 1) != 0)
          {
            return;
          }
          entity.collisionFlags0c &= 0xFFFFEFFFu;

          const EntityModelBinding *binding =
              modelStore_.bindingForTypeId(entity.effectiveTypeId());
          if (binding == nullptr || binding->model == nullptr || !binding->model->spriteStrip)
          {
            return;
          }

          // Bit 0x1000 is the screen-space branch. FUN_002d73e8 has already put
          // pixels in +0x20/+0x24 and its projected depth word in +0x28, so
          // there is nothing to transform: the position converts straight to GS
          // 12.4 units. 5120 is 320 * 16 and 1792 is 224 * 8 -- note the Y
          // origin the cursor writes is 220, four pixels above the one the draw
          // subtracts, which is the original's own asymmetry.
          const bool screenSpace = (entity.halfword08 & 0x1000u) != 0;
          if (screenSpace)
          {
            orphen::ported::render::SpriteBuildInputs inputs;
            inputs.screenSpace1000 = true;
            inputs.scaleX14c = entity.scale14c;
            inputs.scaleY150 = entity.scaleZ150;
            inputs.gsOriginX = static_cast<int>(entity.positionX20 * 16.0f + 32768.0f - 5120.0f);
            inputs.gsOriginY = static_cast<int>(entity.positionZ24 * 8.0f + 32768.0f - 1792.0f);
            inputs.projectionScaleX = viewProjection.projection.at(0, 0);
            inputs.projectionScaleY = viewProjection.projection.at(1, 1);
            inputs.screenCentreX = viewProjection.projection.at(2, 0);
            inputs.screenCentreY = viewProjection.projection.at(2, 1);
            // The inverse of FUN_0020f3e0's depth key, so the re-projected quad
            // lands at the depth the GS z names.
            const float keyed = static_cast<float>(entity.cursorProjectedDepth28) -
                                orphen::ported::render::kDAT_003555a0_depthOffset;
            inputs.viewZ = keyed > 0.0f
                               ? orphen::ported::render::kDAT_003555a4_depthNumerator / keyed
                               : orphen::ported::render::kDAT_0035209c_spriteNearClip;
            inputs.screenSpaceGsZ = entity.cursorProjectedDepth28;
            inputs.screenSpaceDepthBias = entity.depthBias133;
            // FUN_0020f510:0x0020F55C latches +0x08 bit 0x40 in the same load
            // that picks the bit-0x1000 branch, so "draw over the world" is not
            // a world-space-only test. The type 0x68 health bar carries both.
            inputs.forceFront = (entity.halfword08 & 0x0040u) != 0;
            // FUN_0020f510:0x0020fdb0. Bit 0x400 turns the quad about the
            // sprite origin by the angles at +0x168 -- for the target cursor,
            // pi/4 while selected and a slow drift otherwise.
            inputs.rotatedCorners400 = (entity.halfword08 & 0x0400u) != 0;
            inputs.spriteAngle168 = entity.spriteAngle168;
            inputs.flatColour = true;
            inputs.textureSlot = binding->textureSlot;
            orphen::ported::render::FUN_0020f510_build_quads(*binding->model, entity.poseColumnAc,
                                                             inputs, quads);
            entity.collisionFlags0c |= 0x1000u;
            return;
          }

          // FUN_0020f510:0x0020f56c. The near clip is DAT_0035209c and the far
          // one is the scene's draw distance; both are strict.
          const orphen::ported::psm2::Vec3 world{entity.positionX20, entity.positionZ24,
                                                 entity.positionY28};
          const auto viewSpace = viewProjection.toViewSpace(world);
          if (viewSpace.z <= orphen::ported::render::kDAT_0035209c_spriteNearClip ||
              viewSpace.z >= mapViewer_.drawDistance())
          {
            return;
          }

          const float projectionScaleX = viewProjection.projection.at(0, 0);
          const float projectionScaleY = viewProjection.projection.at(1, 1);
          const float screenCentreX = viewProjection.projection.at(2, 0);
          const float screenCentreY = viewProjection.projection.at(2, 1);

          // FUN_0020b600 (0x0020b600): the VU0 transform-and-project, whose
          // vftoi0 truncates the result to integer GS 12.4 units. This is the
          // origin every corner of every quad is built on top of.
          const int gsOriginX = static_cast<int>(
              viewSpace.x * projectionScaleX / viewSpace.z + screenCentreX);
          const int gsOriginY = static_cast<int>(
              viewSpace.y * projectionScaleY / viewSpace.z + screenCentreY);

          // 0x0020f594-0x0020f5cc: a generous window about the GS centre, so a
          // sprite whose origin has left the screen but whose quad has not is
          // still drawn.
          if (gsOriginX < orphen::ported::render::kSpriteCullMinX ||
              gsOriginX > orphen::ported::render::kSpriteCullMaxX ||
              gsOriginY < orphen::ported::render::kSpriteCullMinY ||
              gsOriginY > orphen::ported::render::kSpriteCullMaxY)
          {
            return;
          }

          orphen::ported::render::SpriteBuildInputs inputs;
          inputs.scaleX14c = entity.scale14c;
          inputs.scaleY150 = entity.scaleZ150;
          inputs.gsOriginX = gsOriginX;
          inputs.gsOriginY = gsOriginY;
          inputs.projectionScaleX = projectionScaleX;
          inputs.projectionScaleY = projectionScaleY;
          inputs.screenCentreX = screenCentreX;
          inputs.screenCentreY = screenCentreY;
          // FUN_0020f3e0:0x0020f4a0 stages G = 2 * DAT_00355658 at workspace
          // +0x84 -- the camera zoom, not a constant.
          inputs.projectionG = 2.0f * fieldCamera_.fGpffffb6e8_zoomLog2();
          inputs.viewZ = viewSpace.z;
          // 0x0020f6f8: entity +0x133 scaled by DAT_003520a0, staged at +0x88.
          inputs.entityDepthBias =
              static_cast<float>(entity.depthBias133) *
              orphen::ported::render::kDAT_003520a0_entityDepthBiasScale;
          // FUN_0020f510:0x0020f544 latches +0x08 bit 0x40 into the workspace;
          // the record loop reads it back to pin the GS z at 0xFFFF.
          inputs.forceFront = (entity.halfword08 & 0x0040u) != 0;
          inputs.rotatedCorners400 = (entity.halfword08 & 0x0400u) != 0;
          inputs.spriteAngle168 = entity.spriteAngle168;
          inputs.textureSlot = binding->textureSlot;
          inputs.ambient[0] = ambient[0];
          inputs.ambient[1] = ambient[1];
          inputs.ambient[2] = ambient[2];
          // +0x08 bit 0x4000 takes FUN_0020f510's flat-0x80 branch and skips
          // the lighting entirely.
          inputs.flatColour = (entity.halfword08 & 0x4000u) != 0;
          if (!inputs.flatColour)
          {
            // The VU0 point-light contribution at the sprite's own position,
            // the same call the map draw makes per vertex.
            const auto &sceneLighting = mapViewer_.sceneLighting();
            float additive[3] = {0.0f, 0.0f, 0.0f};
            if (sceneLighting.pointLightCount != 0)
            {
              sceneLighting.FUN_0020b430_pointLightBytes(world, 0, additive);
            }
            for (int channel = 0; channel < 3; ++channel)
            {
              const int level = static_cast<int>(additive[channel]);
              inputs.dynamic[channel] =
                  static_cast<std::uint8_t>(level < 0 ? 0 : (level > 0xFF ? 0xFF : level));
            }
          }

          orphen::ported::render::FUN_0020f510_build_quads(*binding->model, entity.poseColumnAc,
                                                           inputs, quads);
          entity.collisionFlags0c |= 0x1000u;
        });

    // FUN_002d3218:11 draws each live particle through FUN_002d3058 in the same
    // walk that steps it, in pool order. The port steps during the sim and
    // collects here instead, which puts the same particles in the same order in
    // the same bucket -- FUN_002d3058's own guard is only FUN_0020b600's clip
    // flags, with no near, far or window test of the kind the sprites get.
    // FUN_002D3218 runs from FUN_002239C8's mode-0 tail and draws in the same
    // walk that steps it, so a frame that left for FUN_002241E0 emits none of
    // it. The pool publishes straight from its record array rather than from a
    // draw list, so the mode has to be asked here. Same for the two below.
    if (DAT_00354d2c_gameMode_ == orphen::ported::player::kGameModeField &&
        DAT_00355620_particles_.DAT_00355e0c_behaviour() !=
            orphen::ported::entity::ParticleBehaviour::None)
    {
      const float projectionScaleX = viewProjection.projection.at(0, 0);
      const float projectionScaleY = viewProjection.projection.at(1, 1);
      const float screenCentreX = viewProjection.projection.at(2, 0);
      const float screenCentreY = viewProjection.projection.at(2, 1);

      for (const auto &particle : DAT_00355620_particles_.particles())
      {
        if (particle.alive1c == 0)
        {
          continue;
        }
        const orphen::ported::psm2::Vec3 world{particle.x00, particle.y04, particle.z08};
        const auto viewSpace = viewProjection.toViewSpace(world);
        // FUN_0020b600 clamps w rather than rejecting it, and FUN_002d3058 only
        // drops the particle on the clip flags. Behind the eye is the one case
        // the clamp cannot save, and drawing it would smear a spark across the
        // screen, so it is the one thing rejected here.
        if (viewSpace.z <= orphen::ported::render::kDAT_0035209c_spriteNearClip)
        {
          continue;
        }

        orphen::ported::render::ParticleQuadInputs inputs;
        inputs.gsOriginX = static_cast<int>(
            viewSpace.x * projectionScaleX / viewSpace.z + screenCentreX);
        inputs.gsOriginY = static_cast<int>(
            viewSpace.y * projectionScaleY / viewSpace.z + screenCentreY);
        inputs.viewZ = viewSpace.z;
        inputs.projectionScaleX = projectionScaleX;
        inputs.projectionScaleY = projectionScaleY;
        inputs.screenCentreX = screenCentreX;
        inputs.screenCentreY = screenCentreY;
        inputs.widthUnits = particle.widthUnits1e;
        inputs.heightUnits = particle.heightUnits20;
        inputs.colour = particle.colour18;

        quads.push_back(orphen::ported::render::FUN_002d3058_build_particle_quad(inputs));
      }
    }

    // FUN_0021A760's draw half. Same split as the pool above: stepped in the
    // simulation, collected here in pool order. The near cutoff is the
    // original's own -- fGpffff839C, on the projected q rather than on z -- and
    // it rejects a puff that is *too close*, which is the opposite way round
    // from every other sprite in the frame.
    if (DAT_00354d2c_gameMode_ == orphen::ported::player::kGameModeField &&
        DAT_00355a9c_dust_.aliveCount() > 0)
    {
      const float projectionScaleX = viewProjection.projection.at(0, 0);
      const float projectionScaleY = viewProjection.projection.at(1, 1);
      const float screenCentreX = viewProjection.projection.at(2, 0);
      const float screenCentreY = viewProjection.projection.at(2, 1);

      for (const auto &puff : DAT_00355a9c_dust_.puffs())
      {
        if (!puff.alive() || puff.total1e == 0)
        {
          continue;
        }
        const orphen::ported::psm2::Vec3 world{puff.x00, puff.y04, puff.z08};
        const auto viewSpace = viewProjection.toViewSpace(world);
        if (viewSpace.z <= orphen::ported::render::kDAT_0035209c_spriteNearClip)
        {
          continue;
        }
        if (1.0f / viewSpace.z > orphen::ported::entity::kFGpffff839c_dustNearCutoff)
        {
          continue;
        }

        orphen::ported::entity::DustQuadInputs inputs;
        inputs.gsOriginX =
            static_cast<int>(viewSpace.x * projectionScaleX / viewSpace.z + screenCentreX);
        inputs.gsOriginY =
            static_cast<int>(viewSpace.y * projectionScaleY / viewSpace.z + screenCentreY);
        inputs.viewZ = viewSpace.z;
        inputs.projectionScaleX = projectionScaleX;
        inputs.projectionScaleY = projectionScaleY;
        inputs.screenCentreX = screenCentreX;
        inputs.screenCentreY = screenCentreY;
        inputs.size = puff.size18;
        inputs.shape = puff.shape21;
        inputs.colour = puff.colour24;
        // `(remaining << 7) / total`, an integer divide in the original.
        inputs.alpha = (static_cast<int>(puff.remaining1c) << 7) / static_cast<int>(puff.total1e);

        quads.push_back(orphen::ported::entity::FUN_0021a820_build_dust_quad(inputs));
      }
    }

    // FUN_0021AFA0's and FUN_0021B398's draw halves, in the place FUN_002192C0
    // gives FUN_0021AD98 -- before the haze field's. Both go through
    // FUN_002190F8, so they are world-space quads with four independent depths,
    // shaped like the hit sparks rather than like the other pools' screen-space
    // sprites.
    for (const auto &drop : DAT_00355ac0_rain_.drawList())
    {
      orphen::ported::render::SpriteQuad quad;
      quad.oriented = true;
      bool visible = true;
      for (int corner = 0; corner < 4; ++corner)
      {
        const auto view = viewProjection.toViewSpace(drop.corners[corner]);
        // FUN_00218EE0, the same guard the hit sparks take: one corner too near
        // the eye drops the whole quad.
        if (!(view.z >= orphen::ported::entity::kHitSparkMinViewDepth))
        {
          visible = false;
          break;
        }
        quad.cornerX[corner] = view.x;
        quad.cornerY[corner] = view.y;
        quad.cornerZ[corner] = view.z;
        const auto &texels = drop.splash ? orphen::ported::entity::kRainSplashTexels
                                         : orphen::ported::entity::kRainStreakTexels;
        quad.cornerU[corner] = texels[corner][0];
        quad.cornerV[corner] = texels[corner][1];
      }
      if (!visible)
      {
        continue;
      }

      // 0xF0808080 on a streak; a splash keeps 0xF0F0F0 and replaces the top
      // byte with its fade.
      //
      // **FUN_00207DE8:130-141 halves all four channels on the way in**, the
      // same fold the dust pool takes, because the packet's texture halfword is
      // non-zero. 0x80 is 1.0 on the GS, so a streak reaches it at 0.5 grey and
      // alpha 0.9375 -- not the 1.0 white and clamped 1.875 alpha the raw
      // packet word reads as. Confirmed against a GS dump of s01_e013 at frame
      // 11524: every one of the 411 streak draws carries vertex colour
      // (64, 64, 64, 120), which is exactly 0xF0808080 folded.
      const std::uint32_t base = drop.splash ? orphen::ported::entity::kRainSplashColour
                                             : orphen::ported::entity::kRainStreakColour;
      const std::uint32_t colour =
          (base & 0x00FFFFFFu) | (static_cast<std::uint32_t>(drop.alpha & 0xFF) << 24);
      for (int channel = 0; channel < 4; ++channel)
      {
        quad.colour[channel] =
            static_cast<float>(((colour >> (channel * 8)) & 0xFEu) >> 1) / 128.0f;
      }
      quad.blendMode = orphen::ported::entity::kRainBlendMode;
      quad.textureSlot = orphen::ported::entity::kRainTextureSlot;
      quad.clutBank = 0; // packet halfword 0x0020 on a PSMT4 page
      quad.displayListBucket = orphen::ported::entity::kRainDisplayListBucket;
      quad.depthTest = true;
      quads.push_back(quad);
    }

    // FUN_0021B8B0's two draws, in FUN_0021B648's place right after the rain.
    // The same FUN_002190F8 world-space quad, the same near guard and the same
    // channel-halving fold.
    for (const auto &flake : DAT_00355ae0_snow_.drawList())
    {
      orphen::ported::render::SpriteQuad quad;
      quad.oriented = true;
      bool visible = true;
      for (int corner = 0; corner < 4; ++corner)
      {
        const auto view = viewProjection.toViewSpace(flake.corners[corner]);
        if (!(view.z >= orphen::ported::entity::kHitSparkMinViewDepth))
        {
          visible = false;
          break;
        }
        quad.cornerX[corner] = view.x;
        quad.cornerY[corner] = view.y;
        quad.cornerZ[corner] = view.z;
        quad.cornerU[corner] = orphen::ported::entity::kSnowTexels[corner][0];
        quad.cornerV[corner] = orphen::ported::entity::kSnowTexels[corner][1];
      }
      if (!visible)
      {
        continue;
      }
      const std::uint32_t colour = (orphen::ported::entity::kSnowColour & 0x00FFFFFFu) |
                                   (static_cast<std::uint32_t>(flake.alpha & 0xFF) << 24);
      for (int channel = 0; channel < 4; ++channel)
      {
        quad.colour[channel] =
            static_cast<float>(((colour >> (channel * 8)) & 0xFEu) >> 1) / 128.0f;
      }
      quad.blendMode = orphen::ported::entity::kSnowBlendMode;
      quad.textureSlot = orphen::ported::entity::kSnowTextureSlot;
      quad.clutBank = 0; // packet halfword 0x0020 on a PSMT4 page
      quad.displayListBucket = orphen::ported::entity::kSnowDisplayListBucket;
      quad.depthTest = true;
      quads.push_back(quad);
    }

    // FUN_0021C288's draw half, in the place FUN_002192C0 gives FUN_0021BEF0:
    // after the dust and before the spray. The near cutoff and the fade that
    // goes with it are the original's own, and they are applied here because
    // both read the projected q -- which is 1/viewZ, so a *large* q is a record
    // that has come close to the eye, and this pool rejects those rather than
    // the far ones.
    std::vector<orphen::ported::render::SpriteQuad> frontHaze;
    for (const auto &particle : DAT_00355b50_haze_.drawList())
    {
      if (!drawHazeField_)
      {
        break;
      }
      const auto viewSpace = viewProjection.toViewSpace(particle.world);
      if (viewSpace.z <= orphen::ported::render::kDAT_0035209c_spriteNearClip)
      {
        continue;
      }
      const float q = 1.0f / viewSpace.z;
      if (q > orphen::ported::entity::kDAT_00352350_hazeNearCutoff)
      {
        continue;
      }

      int alpha = particle.alpha;
      if (q >= orphen::ported::entity::kDAT_00352354_hazeFadeStart)
      {
        alpha = static_cast<int>(
            static_cast<float>(alpha) *
            ((orphen::ported::entity::kDAT_00352350_hazeNearCutoff - q) /
             orphen::ported::entity::kDAT_00352358_hazeFadeSpan));
      }

      orphen::ported::entity::HazeQuadInputs inputs;
      inputs.gsOriginX = static_cast<int>(
          viewSpace.x * viewProjection.projection.at(0, 0) / viewSpace.z +
          viewProjection.projection.at(2, 0));
      inputs.gsOriginY = static_cast<int>(
          viewSpace.y * viewProjection.projection.at(1, 1) / viewSpace.z +
          viewProjection.projection.at(2, 1));

      // FUN_0021C288:130. The record is dropped when FUN_0020B6A0's projection
      // comes back with a sign bit set on x, y or z -- the widened screen rect,
      // whose constants are in ported/render/original_sprite_pass.h. Every
      // other pool in this file applies the same test in the original and none
      // of them do here yet; the haze is where it shows, because its sprite is
      // wider than the screen.
      if (orphen::ported::render::FUN_0020b6a0_clip_rejects(
              static_cast<float>(inputs.gsOriginX), static_cast<float>(inputs.gsOriginY)))
      {
        continue;
      }
      inputs.viewZ = viewSpace.z;
      inputs.projectionScaleX = viewProjection.projection.at(0, 0);
      inputs.projectionScaleY = viewProjection.projection.at(1, 1);
      inputs.screenCentreX = viewProjection.projection.at(2, 0);
      inputs.screenCentreY = viewProjection.projection.at(2, 1);
      inputs.cornerScale = DAT_00355b50_haze_.DAT_00355b38_cornerScale();
      inputs.corners = DAT_00355b50_haze_.DAT_00315638_corners();
      inputs.alpha = alpha;
      inputs.front = particle.front;

      (particle.front ? frontHaze : quads)
          .push_back(orphen::ported::entity::FUN_0021c288_build_haze_quad(inputs));
    }
    // Bucket 0x1005 is drawn head-first and FUN_002239C8 submits this pool
    // after FUN_0020F3E0's sprites, so the haze goes *under* the sprites that
    // share it -- the field HP gauge. The records keep their own order, because
    // FUN_00207DE8 appends consecutive packets for one bucket to one chain.
    // Leading the list puts them first in the bucket after the stable sort.
    quads.insert(quads.begin(), frontHaze.begin(), frontHaze.end());

    // FUN_0021E808's draw half, collected by the step above. The corners are
    // built here because the billboard turn needs the camera yaw, which the
    // simulation half does not have -- FUN_0021E5E0 builds the same matrix once
    // for the whole pool, so it is hoisted out of the loop the way it is there.
    for (const auto &particle : DAT_00355b58_spray_.drawList())
    {
      const auto corners =
          orphen::ported::entity::FUN_0021e808_build_corners(particle, renderCameraYaw_);

      orphen::ported::render::SpriteQuad quad;
      quad.oriented = true;
      bool visible = true;
      for (int corner = 0; corner < 4; ++corner)
      {
        const auto view = viewProjection.toViewSpace(corners[corner]);
        // FUN_00218EE0, the same guard FUN_002190F8 checks before it submits:
        // one corner too near the eye drops the whole quad.
        if (!(view.z >= orphen::ported::entity::kHitSparkMinViewDepth))
        {
          visible = false;
          break;
        }
        quad.cornerX[corner] = view.x;
        quad.cornerY[corner] = view.y;
        quad.cornerZ[corner] = view.z;
        quad.cornerU[corner] = orphen::ported::entity::kSprayTexels[corner][0];
        quad.cornerV[corner] = orphen::ported::entity::kSprayTexels[corner][1];
      }
      if (!visible)
      {
        continue;
      }

      const std::uint32_t rgb = particle.colour != 0
                                    ? particle.colour
                                    : orphen::ported::entity::kSprayDefaultColour;
      // FUN_00207DE8's textured fold again -- the packet's texture halfword is
      // 0x0021 or 0x0121, both non-zero, so all four channels are halved.
      const auto folded = [](std::uint32_t component)
      { return static_cast<float>((component & 0xFEu) >> 1) / 128.0f; };
      quad.colour[0] = folded(rgb & 0xFFu);
      quad.colour[1] = folded((rgb >> 8) & 0xFFu);
      quad.colour[2] = folded((rgb >> 16) & 0xFFu);
      quad.colour[3] = folded(static_cast<std::uint32_t>(particle.alpha) & 0xFFu);

      quad.blendMode = orphen::ported::entity::kSprayBlendMode;
      quad.textureSlot = orphen::ported::entity::kSprayTextureSlot;
      quad.displayListBucket = orphen::ported::entity::kSprayDisplayListBucket;
      quad.clutBank =
          particle.colour == 0 ? orphen::ported::entity::kSprayDefaultClutBank : 0;
      quad.depthTest = true;
      quads.push_back(quad);
    }

    // FUN_0021F310's draw half. A screen-aligned rectangle in GS units around
    // the projected origin, the way the dust puffs are built and not the way
    // the spray pool's world billboard is.
    if (!DAT_00355b60_fountain_.drawList().empty())
    {
      const float projectionScaleX = viewProjection.projection.at(0, 0);
      const float projectionScaleY = viewProjection.projection.at(1, 1);
      const float screenCentreX = viewProjection.projection.at(2, 0);
      const float screenCentreY = viewProjection.projection.at(2, 1);

      for (const auto &particle : DAT_00355b60_fountain_.drawList())
      {
        const orphen::ported::psm2::Vec3 world{particle.x, particle.y, particle.z};
        const auto viewSpace = viewProjection.toViewSpace(world);
        if (viewSpace.z <= orphen::ported::render::kDAT_0035209c_spriteNearClip)
        {
          continue;
        }
        // DAT_003523CC, the same 0.7 near cutoff the dust pool has: a particle
        // *closer* than about a unit and a half is dropped, not a far one.
        if (1.0f / viewSpace.z >
            orphen::ported::entity::kDAT_003523cc_fountainNearCutoff)
        {
          continue;
        }

        orphen::ported::entity::FountainQuadInputs inputs;
        inputs.gsOriginX =
            static_cast<int>(viewSpace.x * projectionScaleX / viewSpace.z + screenCentreX);
        inputs.gsOriginY =
            static_cast<int>(viewSpace.y * projectionScaleY / viewSpace.z + screenCentreY);
        inputs.viewZ = viewSpace.z;
        inputs.projectionScaleX = projectionScaleX;
        inputs.projectionScaleY = projectionScaleY;
        inputs.screenCentreX = screenCentreX;
        inputs.screenCentreY = screenCentreY;
        inputs.size = particle.size;
        inputs.colour = particle.colour;
        inputs.alpha = particle.alpha;

        quads.push_back(
            orphen::ported::entity::FUN_0021f310_build_fountain_quad(inputs));
      }
    }

    // FUN_00220210's draw half, in the place FUN_002192C0 gives FUN_00220028:
    // straight after the fountain. The rejects run in the original's order --
    // the VU0 box first, then the near cutoff -- because the flame strip only
    // advances on a record that survives both, and taking them the other way
    // round would step it on a frame the GS never saw.
    if (!DAT_00355b6c_plumes_.drawList().empty())
    {
      const float projectionScaleX = viewProjection.projection.at(0, 0);
      const float projectionScaleY = viewProjection.projection.at(1, 1);
      const float screenCentreX = viewProjection.projection.at(2, 0);
      const float screenCentreY = viewProjection.projection.at(2, 1);

      for (const auto &puff : DAT_00355b6c_plumes_.drawList())
      {
        const auto viewSpace = viewProjection.toViewSpace(puff.world);
        if (viewSpace.z <= orphen::ported::render::kDAT_0035209c_spriteNearClip)
        {
          continue;
        }

        orphen::ported::entity::PlumeQuadInputs inputs;
        inputs.gsOriginX =
            static_cast<int>(viewSpace.x * projectionScaleX / viewSpace.z + screenCentreX);
        inputs.gsOriginY =
            static_cast<int>(viewSpace.y * projectionScaleY / viewSpace.z + screenCentreY);
        // FUN_00220210:0x00220374, the `& 0xE0` every pool takes.
        if (orphen::ported::render::FUN_0020b6a0_clip_rejects(
                static_cast<float>(inputs.gsOriginX), static_cast<float>(inputs.gsOriginY)))
        {
          continue;
        }

        // q is 1/viewZ, so a *large* q is a record that has come close to the
        // eye, and this is the pool rejecting those rather than the far ones.
        const float q = 1.0f / viewSpace.z;
        if (q > orphen::ported::entity::kDAT_003523ec_plumeNearCutoff)
        {
          continue;
        }
        int alpha = puff.alpha;
        if (q >= orphen::ported::entity::kDAT_003523f0_plumeFadeStart)
        {
          alpha = static_cast<int>(
              static_cast<float>(alpha) *
              ((orphen::ported::entity::kDAT_003523ec_plumeNearCutoff - q) /
               orphen::ported::entity::kDAT_003523f4_plumeFadeSpan));
        }

        inputs.viewZ = viewSpace.z;
        inputs.projectionScaleX = projectionScaleX;
        inputs.projectionScaleY = projectionScaleY;
        inputs.screenCentreX = screenCentreX;
        inputs.screenCentreY = screenCentreY;
        inputs.size = puff.size;
        inputs.colour = puff.colour;
        inputs.alpha = alpha;
        inputs.clutBank = DAT_00355b6c_plumes_.clutBankOf(puff.index);
        // The one call that mutates: a flame's strip steps by one here, and
        // only here.
        inputs.texels = DAT_00355b6c_plumes_.FUN_00220210_take_texels(puff.index);

        quads.push_back(orphen::ported::entity::FUN_00220210_build_plume_quad(inputs));
      }
    }

    // FUN_00212F38's draw half. The step rebuilt every particle's world
    // position relative to the camera; here each one becomes the quad VU1
    // builds from the single `zoom * scale` float the function stages. The
    // sheet, the blend and the size all came off a GS dump of s01_e014 --
    // original_smoke_cloud.h records the measurement.
    if (!DAT_0054f080_smoke_.drawList().empty())
    {
      const float projectionScaleX = viewProjection.projection.at(0, 0);
      const float projectionScaleY = viewProjection.projection.at(1, 1);
      const float screenCentreX = viewProjection.projection.at(2, 0);
      const float screenCentreY = viewProjection.projection.at(2, 1);
      // :92's template float. DAT_00355658 is the camera zoom the sprite pass
      // doubles into its own G; the smoke takes it undoubled.
      const float zoomTimesScale =
          fieldCamera_.fGpffffb6e8_zoomLog2() * DAT_0054f080_smoke_.DAT_00355a48_scale();
      const std::uint32_t rgb = DAT_0054f080_smoke_.DAT_00355a44_rgb();

      for (const auto &point : DAT_0054f080_smoke_.drawList())
      {
        // TEST_1's ATST GREATER against AREF 0 discards a fully transparent
        // texel on the GS; a particle at the wrap seam is entirely alpha 0, so
        // it costs nothing to drop it here instead. The dump has 141 such
        // quads of 2236 and they contribute no pixels.
        if (point.alpha == 0)
        {
          continue;
        }
        const auto viewSpace = viewProjection.toViewSpace(point.position);
        // The dump's nearest drawn particle sits at view depth 0.4022 and
        // there is nothing below it, so what culls these is the geometry near
        // clip and not the sprite pass's 0.3.
        if (viewSpace.z <= orphen::ported::render::constants::kGeometryNearClip)
        {
          continue;
        }

        orphen::ported::entity::SmokeQuadInputs inputs;
        inputs.gsOriginX =
            static_cast<int>(viewSpace.x * projectionScaleX / viewSpace.z + screenCentreX);
        inputs.gsOriginY =
            static_cast<int>(viewSpace.y * projectionScaleY / viewSpace.z + screenCentreY);
        inputs.viewZ = viewSpace.z;
        inputs.projectionScaleX = projectionScaleX;
        inputs.projectionScaleY = projectionScaleY;
        inputs.screenCentreX = screenCentreX;
        inputs.screenCentreY = screenCentreY;
        inputs.zoomTimesScale = zoomTimesScale;
        inputs.variant = point.sizeIndex / 10;
        inputs.rgb = rgb;
        inputs.alpha = point.alpha;

        quads.push_back(orphen::ported::entity::FUN_00212f38_build_smoke_quad(inputs));
      }
    }

    // FUN_00221608's draw half -- the same screen-space rectangle the fountain
    // pool builds, at a point the entry's own cached matrix has already placed.
    if (!DAT_00355b80_gather_.drawList().empty())
    {
      const float projectionScaleX = viewProjection.projection.at(0, 0);
      const float projectionScaleY = viewProjection.projection.at(1, 1);
      const float screenCentreX = viewProjection.projection.at(2, 0);
      const float screenCentreY = viewProjection.projection.at(2, 1);

      for (const auto &streak : DAT_00355b80_gather_.drawList())
      {
        const orphen::ported::psm2::Vec3 world{streak.x, streak.y, streak.z};
        const auto viewSpace = viewProjection.toViewSpace(world);
        if (viewSpace.z <= orphen::ported::render::kDAT_0035209c_spriteNearClip)
        {
          continue;
        }
        if (1.0f / viewSpace.z > orphen::ported::entity::kDAT_00352418_gatherNearCutoff)
        {
          continue;
        }

        const auto gsOriginX =
            static_cast<int>(viewSpace.x * projectionScaleX / viewSpace.z + screenCentreX);
        const auto gsOriginY =
            static_cast<int>(viewSpace.y * projectionScaleY / viewSpace.z + screenCentreY);
        quads.push_back(orphen::ported::entity::FUN_00221608_build_gather_quad(
            streak, gsOriginX, gsOriginY, viewSpace.z, projectionScaleX, projectionScaleY,
            screenCentreX, screenCentreY));
      }
    }

    // FUN_00220910, the hit sparks, in the slot FUN_002192c0 gives it: the
    // *draw* phase, after both entity passes. That is why they step here and
    // the DAT_00355620 pool steps beside the actor loop -- the original runs
    // them in different halves of the frame. It also steps and draws one spark
    // at a time in a single walk, so a spark that ages out this frame is not
    // drawn; stepping the whole pool first and then collecting the survivors
    // leaves the same set in the same order, because the ten groups own
    // contiguous slices in index order.
    if (DAT_00354d2c_gameMode_ == orphen::ported::player::kGameModeField)
    {
      DAT_00355b74_hitSparks_.FUN_00220910_step(frameTicks);
    }
    if (DAT_00354d2c_gameMode_ == orphen::ported::player::kGameModeField &&
        DAT_00355b74_hitSparks_.DAT_00355b7c_activeGroups() > 0)
    {
      for (const auto &spark : DAT_00355b74_hitSparks_.sparks())
      {
        if (!spark.alive())
        {
          continue;
        }

        const auto streak =
            orphen::ported::entity::FUN_00220c00_build_quad(spark, renderCameraYaw_);

        orphen::ported::render::SpriteQuad quad;
        quad.oriented = true;
        bool visible = true;
        for (int corner = 0; corner < 4; ++corner)
        {
          const auto view = viewProjection.toViewSpace(streak.corners[corner]);
          // FUN_00218ee0. One corner too near the eye drops the whole quad --
          // the original tests all four W lanes and rejects on any of them.
          if (!(view.z >= orphen::ported::entity::kHitSparkMinViewDepth))
          {
            visible = false;
            break;
          }
          quad.cornerX[corner] = view.x;
          quad.cornerY[corner] = view.y;
          quad.cornerZ[corner] = view.z;
          quad.cornerU[corner] =
              orphen::ported::entity::kHitSparkTexels[streak.texelRectangle][corner][0];
          quad.cornerV[corner] =
              orphen::ported::entity::kHitSparkTexels[streak.texelRectangle][corner][1];
        }
        if (!visible)
        {
          continue;
        }

        // FUN_002190f8's param_4, the same 0xF0F0F0F0 on all four vertices --
        // and then FUN_00207DE8:130-141 halves all four, because the packet is
        // textured. The fold was left out here while no capturable scene had a
        // FUN_002190F8 pool alive; s01_e013's rain is one, and its GS dump
        // shows the fold applied to every streak. 0xF0 reaches the GS as 120,
        // so a spark is 0.9375x white, not 1.875x.
        for (int channel = 0; channel < 4; ++channel)
        {
          quad.colour[channel] =
              static_cast<float>(
                  ((orphen::ported::entity::kHitSparkColour >> (channel * 8)) & 0xFEu) >> 1) /
              128.0f;
        }
        quad.blendMode = orphen::ported::entity::kHitSparkBlendMode;
        quad.textureSlot = orphen::ported::entity::kHitSparkTextureSlot;
        quad.displayListBucket = orphen::ported::entity::kHitSparkDisplayListBucket;
        quad.depthTest = true;
        quads.push_back(quad);
      }
    }

    // FUN_00288590's half that draws: a swarm's dust, stepped at the head of
    // FUN_0023FD30. The same FUN_002190F8 path as the sparks.
    if (DAT_00573a30_swarmDust_.DAT_00355d9c_live() > 0)
    {
      using orphen::ported::entity::SwarmDustPool;
      for (const auto &dust : DAT_00573a30_swarmDust_.entries())
      {
        if (dust.kind2c < 0 || dust.drawnAlpha < 0)
        {
          continue;
        }
        const auto corners = SwarmDustPool::FUN_00288590_build_quad(dust, renderCameraYaw_);
        orphen::ported::render::SpriteQuad quad;
        quad.oriented = true;
        bool visible = true;
        for (int corner = 0; corner < 4 && visible; ++corner)
        {
          const auto view = viewProjection.toViewSpace(corners[corner]);
          visible = view.z >= orphen::ported::entity::kHitSparkMinViewDepth;
          quad.cornerX[corner] = view.x;
          quad.cornerY[corner] = view.y;
          quad.cornerZ[corner] = view.z;
          quad.cornerU[corner] = SwarmDustPool::kTexels[corner][0];
          quad.cornerV[corner] = SwarmDustPool::kTexels[corner][1];
        }
        if (!visible)
        {
          continue;
        }
        const std::uint32_t colour = (static_cast<std::uint32_t>(dust.drawnAlpha) << 24) |
                                     (dust.colour28 != 0 ? dust.colour28 : 0xF0F0F0u);
        for (int channel = 0; channel < 4; ++channel)
        {
          quad.colour[channel] =
              static_cast<float>(((colour >> (channel * 8)) & 0xFEu) >> 1) / 128.0f;
        }
        quad.blendMode = SwarmDustPool::kBlendMode;
        quad.textureSlot = SwarmDustPool::kTextureSlot;
        quad.clutBank = dust.colour28 == 0 ? SwarmDustPool::kDefaultClutBank : 0;
        quad.displayListBucket = SwarmDustPool::kDisplayListBucket;
        quad.depthTest = true;
        quads.push_back(quad);
      }
    }

    // FUN_002869D8's half that draws, stepped right after the dust: the wake
    // behind a type 0x86, off the runner's own texture.
    for (const auto &wake : DAT_00355d94_swarmWake_.entries())
    {
      using orphen::ported::entity::SwarmWakePool;
      if (wake.drawnSize <= 0.0f)
      {
        continue;
      }
      const EntityModelBinding *binding =
          modelStore_.bindingForTypeId(entityPool_.slot(wake.owner24).effectiveTypeId());
      if (binding == nullptr || binding->textureSlot < 0 ||
          static_cast<std::size_t>(binding->textureSlot) >=
              orphen::ported::resource::kTextureSlotCount)
      {
        continue;
      }
      const auto &texture =
          modelStore_.textureSlots().slot(static_cast<std::size_t>(binding->textureSlot)).texture;
      const auto corners = SwarmWakePool::FUN_002869d8_build_quad(wake, renderCameraYaw_);
      orphen::ported::render::SpriteQuad quad;
      quad.oriented = true;
      bool visible = true;
      for (int corner = 0; corner < 4 && visible; ++corner)
      {
        const auto view = viewProjection.toViewSpace(corners[corner]);
        visible = view.z >= orphen::ported::entity::kHitSparkMinViewDepth;
        quad.cornerX[corner] = view.x;
        quad.cornerY[corner] = view.y;
        quad.cornerZ[corner] = view.z;
        quad.cornerU[corner] =
            SwarmWakePool::kTexcoords[corner][0] * static_cast<float>(texture.width);
        quad.cornerV[corner] =
            SwarmWakePool::kTexcoords[corner][1] * static_cast<float>(texture.height);
      }
      if (!visible)
      {
        continue;
      }
      for (int channel = 0; channel < 4; ++channel)
      {
        quad.colour[channel] =
            static_cast<float>(((SwarmWakePool::kColour >> (channel * 8)) & 0xFEu) >> 1) / 128.0f;
      }
      quad.blendMode = SwarmWakePool::kBlendMode;
      quad.textureSlot = binding->textureSlot;
      // FUN_00207DE8: a slot at or above 0x18 is a 4-bit page, bank +0x06 >> 8.
      quad.clutBank = binding->textureSlot >= 0x18 ? binding->textureSlot >> 8 : -1;
      quad.displayListBucket = SwarmWakePool::kDisplayListBucket;
      quad.depthTest = true;
      quads.push_back(quad);
    }

    // FUN_002B4878's, the s14_e027 boss's shield. Queued by its handler.
    if (!DAT_00355de0_quarisAura_.drawList().empty())
    {
      using orphen::ported::entity::QuarisAuraPool;
      const EntityModelBinding *binding = modelStore_.bindingForTypeId(QuarisAuraPool::kTextureType);
      if (binding != nullptr && binding->textureSlot >= 0 &&
          static_cast<std::size_t>(binding->textureSlot) <
              orphen::ported::resource::kTextureSlotCount)
      {
        const auto &texture =
            modelStore_.textureSlots().slot(static_cast<std::size_t>(binding->textureSlot)).texture;
        const float projectionScaleX = viewProjection.projection.at(0, 0);
        const float projectionScaleY = viewProjection.projection.at(1, 1);
        const float screenCentreX = viewProjection.projection.at(2, 0);
        const float screenCentreY = viewProjection.projection.at(2, 1);
        for (const auto &mote : DAT_00355de0_quarisAura_.drawList())
        {
          const auto view = viewProjection.toViewSpace(mote.position);
          if (view.z <= orphen::ported::render::kDAT_0035209c_spriteNearClip)
          {
            continue;
          }
          auto quad = QuarisAuraPool::FUN_002b4878_build_quad(
              mote, static_cast<std::int32_t>(view.x * projectionScaleX / view.z + screenCentreX),
              static_cast<std::int32_t>(view.y * projectionScaleY / view.z + screenCentreY), view.z,
              projectionScaleX, projectionScaleY, screenCentreX, screenCentreY,
              static_cast<float>(texture.width), static_cast<float>(texture.height));
          quad.textureSlot = binding->textureSlot;
          quad.clutBank = mote.clutBank;
          quad.depthTest = true;
          quads.push_back(quad);
        }
      }
    }

    // FUN_0020ddc8's and FUN_0020e558's shadows, cast during the pose walk.
    {
      namespace shadow = orphen::ported::render::shadow;
      const auto &texture = modelStore_.textureSlots().slot(shadow::kTextureSlot).texture;
      for (const auto &pending : pendingShadows_)
      {
        orphen::ported::render::SpriteQuad quad;
        quad.oriented = true;
        bool visible = true;
        int depthSum = 0;
        for (int corner = 0; corner < 4; ++corner)
        {
          const auto view = viewProjection.toViewSpace(pending.quad.corner[corner]);
          const float depth = view.z > 0.0f ? viewProjection.screenDepth(view.z) : 0.0f;
          // FUN_0020d820's bounds: every corner between 1 and 0xFFFE.
          if (depth < 1.0f || static_cast<int>(depth) > 0xFFFE)
          {
            visible = false;
            break;
          }
          depthSum += static_cast<int>(depth);
          quad.cornerX[corner] = view.x;
          quad.cornerY[corner] = view.y;
          quad.cornerZ[corner] = view.z;
          quad.cornerU[corner] =
              shadow::kDAT_00314ff0_uv[corner][0] * static_cast<float>(texture.width);
          quad.cornerV[corner] =
              shadow::kDAT_00314ff0_uv[corner][1] * static_cast<float>(texture.height);
        }
        if (!visible)
        {
          continue;
        }
        quad.colour[0] = quad.colour[1] = quad.colour[2] = shadow::kColour;
        quad.colour[3] = pending.quad.alpha;
        quad.blendMode = shadow::kBlendMode;
        quad.textureSlot = shadow::kTextureSlot;
        quad.clutBank = shadow::kClutBank;
        quad.displayListBucket =
            pending.quad.ownDepth
                ? std::clamp(depthSum >> 6, shadow::kLowestBucket, shadow::kHighestBucket)
                : pending.entityBucket;
        quads.push_back(quad);
      }
      pendingShadows_.clear();
    }

    // FUN_0020e840's ribbons, built during the pose walk. They reach the GS
    // through the same display list as everything else here, so they are
    // converted once the camera is in hand and then sorted with the rest.
    for (const auto &ribbon : pendingTrailRibbons_)
    {
      orphen::ported::render::SpriteQuad quad;
      quad.oriented = true;
      quad.untextured = true;
      bool visible = true;
      for (int corner = 0; corner < 4; ++corner)
      {
        const auto view = viewProjection.toViewSpace(ribbon.quad.corner[corner]);
        // FUN_0020d820's per-point test, `z < 0xFFFE`. The projection puts the
        // near plane at exactly 65534, so this is "in front of the near plane"
        // written in screen units, and one corner failing drops the quad.
        if (!(view.z > 0.0f) ||
            !(viewProjection.screenDepth(view.z) <
              static_cast<float>(orphen::ported::render::weaponTrail::kScreenZAtNearPlane)))
        {
          visible = false;
          break;
        }
        quad.cornerX[corner] = view.x;
        quad.cornerY[corner] = view.y;
        quad.cornerZ[corner] = view.z;
        for (int channel = 0; channel < 4; ++channel)
        {
          quad.cornerColour[corner][channel] = ribbon.quad.colour[corner][channel];
        }
      }
      if (!visible)
      {
        continue;
      }
      quad.blendMode = orphen::ported::render::weaponTrail::kBlendMode;
      quad.textureSlot = -1;
      quad.displayListBucket = ribbon.displayListBucket;
      quad.depthTest = true;
      quads.push_back(quad);
    }
    pendingTrailRibbons_.clear();

    // FUN_0020f510:0x00210170 pushes each finished packet into one of 4096
    // depth buckets, or into 0x1005 when the entity asked to be drawn over
    // everything, and the list is walked in ascending bucket order -- back to
    // front. A stable sort on the bucket reproduces that, and keeps the
    // back-to-front order the record loop already established within a strip.
    //
    // The one thing it does not reproduce is that the original links each
    // packet in at the *head* of its bucket, so co-bucketed sprites come out
    // reversed among themselves. The front haze field is placed for it above;
    // the other alpha-blended sources that share a bucket are not.
    std::stable_sort(quads.begin(), quads.end(),
                     [](const orphen::ported::render::SpriteQuad &a,
                        const orphen::ported::render::SpriteQuad &b)
                     { return a.displayListBucket < b.displayListBucket; });

    mapViewer_.setSpriteQuads(std::move(quads));
  }

  void PortRuntime::publishOneSceneObjectView(SceneObjectViewList &views,
                                              std::size_t slot,
                                              orphen::ported::entity::OriginalEntity &entity,
                                              std::uint32_t frameTicks)
  {
          if (!hideSlots_.empty() &&
              std::find(hideSlots_.begin(), hideSlots_.end(), static_cast<int>(slot)) !=
                  hideSlots_.end())
          {
            return;
          }

          // The +0x08 bit 0 test used to live here. It belongs in the walk --
          // see FUN_0020c5a8_hide -- because the status byte it must *not*
          // write is the walk's, not this helper's.
          //
          // LAB_0020c73c, immediately before FUN_0020c810.
          entity.collisionFlags0c &= 0xFFFFCFFFu;

          SceneObjectView view;
          view.slot = slot;
          view.typeId = entity.typeId00;
          view.modelIndex = entity.modelIndex;
          view.position = {entity.positionX20, entity.positionZ24, entity.positionY28};
          view.worldOrigin = view.position;
          view.facingRadians = entity.facingRadians5c;
          view.radius = entity.radius54;
          view.height = entity.height58;
          view.groundHeight = entity.groundHeight4c;
          view.descriptorResolved = entity.modelIndex >= 0;
          view.fadeLevel = entity.fadeLevel134;
          view.fadeColor138 = entity.fadeColor138;
          view.depthBias133 = entity.depthBias133;
          view.overlayBucket08_40 = (entity.halfword08 & 0x40u) != 0;
          view.scale = entity.scale14c;
          view.scaleZ150 = entity.scaleZ150;
          view.rotationX154 = entity.rotationX154;
          view.rotationY158 = entity.rotationY158;

          // FUN_0020C810:0x0020CB18 -- **`+0x0C |= 0x3000`, the "I was drawn
          // this frame" latch**, and the counterpart of the `& 0xFFFFCFFF`
          // above. The original raises it once the entity is past every cull
          // and is going to be submitted; the cull exits (LAB_0020C9AC) leave
          // it down. Nothing reads bit 0x2000; bit 0x1000 is read in three
          // places and every one of them was getting a permanent zero:
          //
          //   FUN_0025A298   a follower is teleported up the lead's trail only
          //                  when it is off camera *and* was not drawn
          //   FUN_0020C810   an attached child takes its parent's transform
          //                  only if the parent was drawn
          //   FUN_0027DC38   the crab fight drops the target marker of
          //                  anything that stopped being drawn
          //
          // The last one is why the boss had no cursor: the crab was pruned and
          // re-marked every frame, so its 0x192 was destroyed and respawned
          // before it could leave its spawn-in clip.
          //
          // An attached child has no view test of its own; it goes by its
          // parent's latch.
          //
          // A culled entity is neither posed nor drawn. That shows: the test is
          // on +0x140, about half a unit for most things, and a model can be
          // far wider. The cast ring's animation 3 lights the whole floor, and
          // Pinnacle of the Sun's camera looks past its centre for a second.
          const std::int32_t parent = entity.parentSlot192;
          const bool drawn =
              parent >= 0 && static_cast<std::size_t>(parent) < orphen::ported::entity::kEntitySlotCount
                  ? (entityPool_.slot(static_cast<std::size_t>(parent)).collisionFlags0c & 0x1000u) != 0
                  : FUN_0020c810_passesCull(entity, renderCamera_, mapViewer_.drawDistance());
          if (!drawn)
          {
            // LAB_0020C9AC, the same three writes the walk's own hide makes.
            FUN_0020c5a8_hide(entity);
            return;
          }
          entity.collisionFlags0c |= 0x3000u;

          attachModel(view, entity, frameTicks);

          // FUN_0020c810's last call, after the bone palette is composed. The
          // ribbon is built here rather than in the draw so the history
          // advances once per simulation step, which is what the original does
          // -- FUN_0020c5a8 runs inside the frame function -- and what keeps
          // --frames reproducible.
          if (view.submitted() && view.model != nullptr && !view.model->trails.empty())
          {
            std::vector<orphen::ported::render::TrailQuad> ribbons;
            DAT_004fbc7c_weaponTrails_.FUN_0020e840_step(*view.model,
                                                         view.bonePalette,
                                                         entity.flagsAa,
                                                         entity.previousTrailMaskB0,
                                                         entity.trailSlotsB1,
                                                         ribbons);
            if (!ribbons.empty())
            {
              const int bucket = orphen::ported::render::FUN_0020eec0_depthBucket(
                  view.worldOrigin, renderCamera_, view.depthBias133);
              for (auto &ribbon : ribbons)
              {
                pendingTrailRibbons_.push_back({ribbon, bucket + 1});
              }
            }
          }

          castShadow(view, entity);
          views.push_back(view);
  }

  void PortRuntime::castShadow(const SceneObjectView &view,
                               const orphen::ported::entity::OriginalEntity &entity)
  {
    const auto *map = mapViewer_.loadedMap();
    if (view.model == nullptr || map == nullptr)
    {
      return;
    }
    orphen::ported::render::ShadowInputs inputs;
    inputs.model = view.model;
    inputs.bonePalette = DAT_00357e00_bonePalettes_[view.slot];
    inputs.opacity1fc = FUN_0020c810_opacity(entity, renderCamera_);
    inputs.DAT_003439c8_light = sceneScript_.state().DAT_003439c8_vector;
    inputs.DAT_00343888_lights = &sceneScript_.state().DAT_00343888_lights;
    inputs.DAT_00355054_letterbox = DAT_00355054_letterbox_.DAT_00355054_mode() != 0;
    inputs.FUN_00227798_ground = [map](float x, float y, float z)
    { return FUN_00227070_sample_ground(*map, x, y, z, 0.0f, 0.0f, 2u, 0u).height; };

    std::vector<orphen::ported::render::ShadowQuad> cast;
    orphen::ported::render::FUN_0020c810_cast_shadow(entity, inputs, cast);
    if (cast.empty())
    {
      return;
    }
    const int bucket = orphen::ported::render::FUN_0020eec0_depthBucket(
        view.worldOrigin, renderCamera_, view.depthBias133);
    for (const auto &quad : cast)
    {
      pendingShadows_.push_back({quad, bucket});
    }
  }

  void PortRuntime::printScriptReport() const
  {
    std::cout << "\n=== scene script report ===\n";
    if (!sceneScript_.loaded())
    {
      std::cout << "no script loaded\n";
      return;
    }

    std::cout << "header:";
    for (std::size_t index = 0; index < orphen::ported::script::kSceneScriptHeaderWordCount; ++index)
    {
      std::cout << " [" << index << "]=0x" << std::hex << sceneScript_.headerWord(index) << std::dec;
    }
    std::cout << "\nentries run:";
    for (const std::string &entry : scriptTrace_.entriesRun())
    {
      std::cout << ' ' << entry;
    }
    std::cout << '\n';

    std::cout << "texture pages:";
    for (std::uint16_t pageId : sceneScript_.texturePageIds())
    {
      std::cout << " 0x" << std::hex << pageId << std::dec;
    }
    std::cout << "\npreloaded resources:";
    for (std::uint16_t resourceId : scriptTrace_.preloadedResources())
    {
      std::cout << " 0x" << std::hex << resourceId << std::dec;
    }
    std::cout << '\n';

    std::cout << "opcodes reached:\n";
    for (const auto &entry : scriptTrace_.opcodes())
    {
      std::cout << "  0x" << std::hex << entry.first << std::dec
                << "  hits=" << entry.second.hitCount
                << "  first=0x" << std::hex << entry.second.firstOffset << std::dec
                << "  " << orphen::ported::script::opcodeSupportName(entry.second.support) << '\n';
    }
    // Two different claims, so two different counters. "operands-only" means the
    // stream stayed in sync and the scene kept running past an effect the port
    // does not reproduce; "unimplemented" means the stream stopped.
    std::cout << "operands-only: " << scriptTrace_.operandsOnlyOpcodeCount() << " distinct, "
              << scriptTrace_.operandsOnlyHitCount() << " hits\n";
    std::cout << "unimplemented: " << scriptTrace_.unimplementedOpcodeCount() << " distinct, "
              << scriptTrace_.unimplementedHitCount() << " hits\n";

    const auto *loadedMap = mapViewer_.loadedMap();
    if (loadedMap != nullptr)
    {
      std::cout << "map object placements: " << loadedMap->DAT_003556e8_objectPlacements.size() << '\n';
      for (std::size_t index = 0; index < loadedMap->DAT_003556e8_objectPlacements.size(); ++index)
      {
        const auto &record = loadedMap->DAT_003556e8_objectPlacements[index];
        std::cout << "  #" << index << " pos=(" << record.position.x << ", " << record.position.y
                  << ", " << record.position.z << ")"
                  << " angle=" << static_cast<int>(record.angle)
                  << " group=" << static_cast<int>(record.group)
                  << " id=" << static_cast<int>(record.id)
                  << " param=" << static_cast<int>(record.param) << '\n';
      }
    }

    // DAT_00355060. A cutscene keeps its cross-frame state here -- most often
    // the pool index of something it spawned, which later opcodes address it by
    // -- so a wrong value shows up as a script waiting on the wrong entity.
    {
      const auto &work = sceneScript_.state().DAT_00355060_work;
      std::cout << "work memory (non-zero):";
      bool any = false;
      for (std::size_t index = 0; index < orphen::ported::script::SceneScriptState::kWorkWordCount; ++index)
      {
        if (work[index] != 0)
        {
          std::cout << "  [" << index << "]=" << work[index];
          any = true;
        }
      }
      std::cout << (any ? "" : "  (all zero)") << '\n';
    }

    // Every line the scene put up, and what set its length. `estimated` lines
    // are the ones with no clip behind them: their pacing is invented, so a
    // scene that reports any is a scene whose cutscene timing is not faithful.
    {
      const auto &lines = dialogueStream_.log();
      if (dialogueStream_.choiceLines() != 0)
      {
        std::cout << "dialogue choices: " << dialogueStream_.choiceLines()
                  << " (control code 0x15; each waits on Cross)\n";
      }
      std::cout << "dialogue lines: " << lines.size() << "  (" << dialogueStream_.measuredLines()
                << " timed by their voice clip, " << dialogueStream_.estimatedLines()
                << " estimated, " << dialogueStream_.emptyLines() << " empty)\n";
      if (dialogueStream_.typewriterHeldLines() != 0)
      {
        std::cout << "  " << dialogueStream_.typewriterHeldLines()
                  << " held open past the clip until the walk reached the terminator, "
                  << dialogueStream_.typewriterHeldFrames() << " frames in total\n";
      }
      std::cout << "dialogue glyphs: " << dialogueStream_.window().glyphsEnqueued()
                << " enqueued, " << dialogueStream_.window().glyphsDropped()
                << " dropped for want of a slot, peak "
                << dialogueStream_.window().peakActiveSlots() << " of "
                << orphen::ported::text::DialogueWindow::kSlotCount << " slots live\n";
      const auto &unhandled = dialogueStream_.window().unhandledCodes();
      if (!unhandled.empty())
      {
        std::cout << "  glyph walk skipped control codes:";
        for (std::uint8_t code : unhandled)
        {
          std::cout << " 0x" << std::hex << static_cast<int>(code) << std::dec;
        }
        std::cout << '\n';
      }
      std::uint32_t heldFrames = 0;
      for (const auto &entry : lines)
      {
        heldFrames += entry.holdFrames;
        std::cout << "  frame " << entry.frame << "  @0x" << std::hex << entry.recordOffset
                  << std::dec << "  voice " << entry.voiceId << "  " << entry.holdFrames << 'f'
                  << (entry.measured ? "" : " (estimated)") << "  " << entry.speaker << ": \""
                  << entry.line << "\"\n";
      }
      if (!lines.empty())
      {
        std::cout << "  total hold " << heldFrames << " frames\n";
      }
    }

    // The flags are the cutscene's own record of what it has finished. Listed in
    // order because that order is the plot.
    std::cout << "event flag changes (opcodes 0x3E..0x40): " << scriptTrace_.eventFlagChanges().size() << '\n';
    for (const auto &change : scriptTrace_.eventFlagChanges())
    {
      std::cout << "  frame " << change.frame << "  flag 0x" << std::hex << change.flagId
                << (change.set ? " set" : " cleared") << "  at 0x" << change.scriptOffset << std::dec
                << '\n';
    }

    if (!scriptTrace_.objectMethods().empty())
    {
      std::cout << "object methods called (opcode 0xBD -> FUN_00242a18):\n";
      for (const auto &entry : scriptTrace_.objectMethods())
      {
        std::cout << "  method 0x" << std::hex << entry.first << std::dec
                  << "  calls=" << entry.second;
        if (entry.first >= 0x70 && entry.first <= 0x72)
        {
          std::cout << "  (voice: VOICE.BIN is not in the disc root)";
        }
        std::cout << '\n';
      }
    }

    // FUN_0025ce30. The order and the frame each record lands on are the
    // cutscene's timing, so they are listed rather than totalled.
    std::cout << "event streams armed (opcode 0xA1): " << scriptTrace_.eventStreamsArmed().size() << '\n';
    for (const auto &armed : scriptTrace_.eventStreamsArmed())
    {
      std::cout << "  frame " << armed.frame << " channel " << static_cast<int>(armed.channel)
                << " stream 0x" << std::hex << armed.streamOffset << std::dec << '\n';
    }
    std::cout << "event records dispatched: " << scriptTrace_.eventDispatches().size() << '\n';
    for (const auto &dispatch : scriptTrace_.eventDispatches())
    {
      std::cout << "  frame " << dispatch.frame << " ch" << static_cast<int>(dispatch.channel)
                << " delay=" << dispatch.delayUnits
                << " gate=0x" << std::hex << dispatch.gate
                << " -> 0x" << dispatch.targetOffset << std::dec;
      if (dispatch.toDialogue)
      {
        std::cout << "  dialogue";
      }
      else if (dispatch.slot >= 0)
      {
        std::cout << "  slot " << dispatch.slot;
      }
      else
      {
        std::cout << "  NO FREE SLOT";
      }
      std::cout << '\n';
    }

    std::cout << "spawns: " << scriptTrace_.spawns().size() << '\n';
    for (const auto &spawn : scriptTrace_.spawns())
    {
      std::cout << "  type=0x" << std::hex << spawn.typeId << std::dec
                << " slot=" << (spawn.allocated ? std::to_string(spawn.slot) : std::string("none"))
                << (spawn.descriptorResolved ? " descriptor" : " NO-DESCRIPTOR")
                << (spawn.positioned ? " placed" : " unplaced")
                << (spawn.grounded ? " grounded" : "")
                << " at (" << spawn.x << ", " << spawn.y << ", " << spawn.z << ")\n";
    }

    std::cout << "spawn source is " << spawnSourceLabel_ << '\n';

    std::cout << "per-frame entry: " << scriptTrace_.tickRunCount() << " runs, "
              << scriptTrace_.slotRunCount() << " object-script slot runs\n";
    std::cout << "object script slots occupied: " << sceneScript_.occupiedObjectScriptSlots()
              << " of " << orphen::ported::script::kObjectScriptSlotCount
              << (runScriptTick_ ? " (ticked)" : " (not ticked; pass --scr-tick)") << '\n';

    if (!scriptTrace_.terrainTriggers().empty())
    {
      // Where the triangles carrying each tested mask actually are, so a trigger
      // can be walked onto -- or spawned onto with --spawn -- on purpose. Keyed
      // by the mask the script asked about rather than by the terrain word,
      // because a mask above the low byte never appears in the panel-code list
      // below: s01_e014 tests 0x100, 0x400, 0x4000 and 0x10000, and four of its
      // ten zones were invisible here.
      std::map<std::uint32_t, std::pair<std::size_t, orphen::ported::psm2::Vec3>> maskCentroids;
      if (const auto *map = mapViewer_.loadedMap(); map != nullptr)
      {
        for (const auto &entry : scriptTrace_.terrainTriggers())
        {
          auto &accumulator = maskCentroids[entry.second.mask];
          for (const auto &triangle : map->derivedTriangles)
          {
            if (triangle.primitiveIndex >= map->DAT_003556b0_dRecords78.size() ||
                (map->DAT_003556b0_dRecords78[triangle.primitiveIndex].terrainFlags &
                 entry.second.mask) == 0)
            {
              continue;
            }
            for (const auto vertexIndex : triangle.vertexIndices)
            {
              const auto &position = map->DAT_0035569c_sectionCRecords.at(vertexIndex).position;
              accumulator.second.x += position.x;
              accumulator.second.y += position.y;
              accumulator.second.z += position.z;
            }
            accumulator.first += triangle.vertexIndices.size();
          }
        }
      }

      std::cout << "terrain triggers (opcode 0x61, the floor panels):\n";
      for (const auto &entry : scriptTrace_.terrainTriggers())
      {
        std::cout << "  @0x" << std::hex << entry.first
                  << " mask=0x" << entry.second.mask
                  << " word=+0x" << ((entry.second.selector & 0x80u) != 0 ? 0x70 : 0x6C)
                  << " (selector 0x" << static_cast<unsigned>(entry.second.selector) << ")"
                  << " lastSeen=0x" << entry.second.observedWord << std::dec
                  << " tests=" << entry.second.tests
                  << " passes=" << entry.second.passes;
        const auto centroid = maskCentroids.find(entry.second.mask);
        if (centroid == maskCentroids.end() || centroid->second.first == 0)
        {
          // No triangle in the map carries the bit, so the trigger can never
          // fire. That is a port bug -- or a mask read wrong -- rather than a
          // panel the player has simply not stepped on.
          std::cout << "  NO TRIANGLE CARRIES THIS BIT";
        }
        else
        {
          const float count = static_cast<float>(centroid->second.first);
          std::cout << "  --spawn " << std::fixed << std::setprecision(2)
                    << centroid->second.second.x / count << ","
                    << centroid->second.second.y / count << ","
                    << centroid->second.second.z / count << std::defaultfloat;
        }
        std::cout << '\n';
      }

      // Which panel bits the map actually carries, so a panel that never fires
      // can be told apart from one the port cannot see. A `passes=0` line means
      // nothing on its own -- the player has to be standing on the surface --
      // but a mask with no matching triangle anywhere is a port bug.
      if (const auto *map = mapViewer_.loadedMap(); map != nullptr)
      {
        std::map<std::uint32_t, std::size_t> wordCounts;
        for (const auto &triangle : map->derivedTriangles)
        {
          if (triangle.primitiveIndex < map->DAT_003556b0_dRecords78.size())
          {
            ++wordCounts[map->DAT_003556b0_dRecords78[triangle.primitiveIndex].terrainFlags];
          }
        }
        std::uint32_t unionWord = 0;
        for (const auto &entry : wordCounts)
        {
          unionWord |= entry.first;
        }
        std::cout << "  map terrain words: " << wordCounts.size() << " distinct, union=0x"
                  << std::hex << unionWord << std::dec << '\n';

        // Where each panel lives, so a trigger can be walked onto on purpose.
        // The centroid is enough: a panel is a handful of triangles.
        //
        // Grouped by the whole low byte rather than a bit at a time, because
        // that is how the script reads them. s01_e012's exit script is eight
        // branches that each spell out all four of bits 0x10..0x80 -- the
        // doorway it wants is `!0x10 && 0x20 && 0x40 && !0x80`, so the panels
        // are a code and not four independent switches. Averaging per bit
        // mixes tiles from different codes and lands the centroid on a spot
        // that satisfies none of them.
        std::map<std::uint32_t, std::pair<std::size_t, std::pair<float, float>>> panelCentroids;
        for (const auto &triangle : map->derivedTriangles)
        {
          if (triangle.primitiveIndex >= map->DAT_003556b0_dRecords78.size())
          {
            continue;
          }
          const std::uint32_t code =
              map->DAT_003556b0_dRecords78[triangle.primitiveIndex].terrainFlags & 0xFFu;
          if (code == 0)
          {
            continue;
          }
          auto &accumulator = panelCentroids[code];
          for (const auto vertexIndex : triangle.vertexIndices)
          {
            const auto &position = map->DAT_0035569c_sectionCRecords.at(vertexIndex).position;
            accumulator.second.first += position.x;
            accumulator.second.second += position.y;
          }
          accumulator.first += triangle.vertexIndices.size();
        }
        for (const auto &entry : panelCentroids)
        {
          const float count = static_cast<float>(entry.second.first);
          std::cout << "    panel code 0x" << std::hex << entry.first << std::dec
                    << " centred near (" << std::fixed << std::setprecision(2)
                    << entry.second.second.first / count << ", "
                    << entry.second.second.second / count << ")"
                    << std::defaultfloat << '\n';
        }
      }
    }

    if (!scriptTrace_.playerLocks().empty() || scriptTrace_.battleBootCount() != 0 ||
        !scriptTrace_.fadesArmed().empty())
    {
      std::cout << "panel outcomes reached:\n";
      for (const auto &event : scriptTrace_.fadesArmed())
      {
        std::cout << "  0x85/0x87 fullscreen fade armed: bank=" << event.bank
                  << " rate=" << event.rate
                  << " rgb=0x" << std::hex << event.packedRgb << std::dec
                  << " hits=" << event.hits
                  << (event.bank == 0 ? "  (bank 0 uncovers; 0x88 steps it)"
                                      : "  (bank 1 covers; 0x86 steps it)")
                  << '\n';
      }
      for (const auto &entry : scriptTrace_.playerLocks())
      {
        std::cout << "  0x6D player lock mode=" << entry.first << " hits=" << entry.second
                  << (entry.first < 1 ? "  (state 10; the controller does nothing while it is set)" : "  (release)")
                  << '\n';
      }
      if (scriptTrace_.battleBootCount() != 0)
      {
        std::cout << "  0xE1 save/menu mode hits=" << scriptTrace_.battleBootCount()
                  << "  (flag 0x8EE cleared, mode 0x10 raised; no menu to hand off to)\n";
      }
      if (scriptTrace_.sceneChangeCount() != 0)
      {
        std::cout << "  0x8E scene change requested hits=" << scriptTrace_.sceneChangeCount()
                  << " last destination=" << scriptTrace_.lastSceneChange()
                  << "  (FUN_0022b300's map load is not ported; the scene stays put)\n";
      }
    }

    {
      // A slot with radius 0 is a free slot: FUN_00266050 allocates on it and
      // FUN_0020b430 skips it, so a scene that never gives one a radius is a
      // scene with no dynamic lighting at all. Both EE dumps read all sixteen
      // radii as 0.0, so this line is how the port says whether the VU0 falloff
      // is worth porting rather than assuming either way.
      const auto &lights = sceneScript_.state().DAT_00343888_lights;
      if (lights.everLiveMask() != 0)
      {
        std::cout << "dynamic lights (0xBF/0xC0 alloc, 0xC4 radius): peak radius "
                  << lights.peakRadius() << '\n';
        for (std::uint32_t index = 0; index < orphen::ported::render::LightTable::kSlotCount; ++index)
        {
          if ((lights.everLiveMask() & (1u << index)) == 0)
          {
            continue;
          }
          const auto &light = lights.slot(index);
          std::cout << "  slot " << index
                    << " pos=(" << std::fixed << std::setprecision(2) << light.x << ","
                    << light.y << "," << light.z << ")" << std::defaultfloat
                    << " rgb=(" << static_cast<int>(light.red) << ","
                    << static_cast<int>(light.green) << "," << static_cast<int>(light.blue) << ")"
                    << " radius=" << light.radius
                    << (light.radius == 0.0f ? "  (released)" : "  (live)") << '\n';
        }
      }
      else
      {
        std::cout << "dynamic lights: none ever given a radius"
                     "  (the whole table stays free, as both EE dumps read it)\n";
      }
    }

    if (!scriptTrace_.fadeTracksArmed().empty())
    {
      std::cout << "colour ramps (0x9A arm / 0x9B step / 0x9C read):\n";
      for (const auto &entry : scriptTrace_.fadeTracksArmed())
      {
        const auto &state = sceneScript_.state().DAT_00572078_fadeTracks.track(entry.first);
        std::cout << "  track " << entry.first
                  << " arms=" << entry.second.arms
                  << " lastDuration=" << entry.second.lastDurationFrames << "f"
                  << " now=(" << static_cast<int>(state.current[0]) << ","
                  << static_cast<int>(state.current[1]) << ","
                  << static_cast<int>(state.current[2]) << ")"
                  << " -> (" << static_cast<int>(state.end[0]) << ","
                  << static_cast<int>(state.end[1]) << ","
                  << static_cast<int>(state.end[2]) << ")\n";
      }
    }

    if (const auto &smear = scriptTrace_.frameFeedback(); smear.alphaWrites != 0)
    {
      // Alpha is a GS blend factor over 128, not 255, so 0x80 is a full
      // replacement of the frame by its predecessor.
      std::cout << "screen smear (0xC8 alpha / 0xC9 alpha+transform, FUN_00201a38):\n"
                << "  writes=" << smear.alphaWrites
                << " non-zero=" << smear.nonZeroAlphaWrites
                << " peak alpha=0x" << std::hex << smear.peakAlpha << std::dec
                << " (" << (smear.peakAlpha * 100) / 128 << "% of the previous frame)\n";
      if (smear.transformWrites != 0)
      {
        std::cout << "  0xC9 transform writes=" << smear.transformWrites
                  << " last: offset=(" << smear.lastTransform[0] << ","
                  << smear.lastTransform[1] << ")"
                  << " scale=(" << smear.lastTransform[2] << ","
                  << smear.lastTransform[3] << ")"
                  << " rotation=" << smear.lastTransform[4] << " tenths of a degree\n";
      }
      else
      {
        std::cout << "  no 0xC9: the copy is drawn 1:1, so this is a ghost and not a zoom\n";
      }
    }

    if (!scriptTrace_.objectRegisters().empty())
    {
      std::cout << "object registers touched (opcodes 0x76..0x7C reach entity fields):\n";
      for (const auto &entry : scriptTrace_.objectRegisters())
      {
        const char *name = orphen::ported::script::objectRegisterFieldName(entry.first);
        std::cout << "  reg 0x" << std::hex << entry.first << std::dec << " -> "
                  << (name ? name : "no case in the original (reads 0)")
                  << "  reads=" << entry.second.reads << " writes=" << entry.second.writes;
        if (entry.second.lastSlot >= 0)
        {
          std::cout << "  last: slot " << entry.second.lastSlot << " = " << entry.second.lastValue;
        }
        if (entry.second.unmodelledHits != 0)
        {
          std::cout << "  UNMODELLED=" << entry.second.unmodelledHits;
          if (entry.second.noEntityHits != 0)
          {
            std::cout << " (" << entry.second.noEntityHits << " with no object selected)";
          }
        }
        std::cout << '\n';
      }
      std::cout << "unmodelled object register writes: " << scriptTrace_.unmodelledObjectRegisterHits() << '\n';
    }
    std::cout << "=== end scene script report ===\n\n";
  }

  // A per-frame script entry that halts does so on every frame, so this reports
  // the first occurrence and then stays quiet. Silence here would be the worst
  // outcome: the tick would look like it was running when it was stopping on its
  // second opcode.
  void PortRuntime::reportTickHalt(const char *what) const
  {
    if (reportedTickHalt_)
    {
      return;
    }
    if (!sceneScript_.lastRunOverran() && !sceneScript_.lastRunHaltedOnUnimplemented())
    {
      return;
    }
    reportedTickHalt_ = true;
    std::cout << "[scr] " << what << " halted on frame " << frameCount_ << ": ";
    if (sceneScript_.lastRunHaltedOnUnimplemented())
    {
      std::cout << "unimplemented opcode 0x" << std::hex << sceneScript_.lastHaltOpcode()
                << " at 0x" << sceneScript_.lastHaltOffset() << std::dec << '\n';
    }
    else
    {
      std::cout << "stream overran the blob at 0x" << std::hex << sceneScript_.lastHaltOffset()
                << " (body 0x" << sceneScript_.lastOverrunEntry() << ")" << std::dec << '\n';
    }
    std::cout << "[scr] further per-frame halts are not reported\n";
  }

  void PortRuntime::printSoundReport() const
  {
    std::cout << "\n=== sound report ===\n";
    std::cout << "cue table: " << soundEngine_.cueCount() << " entries\n";
    for (std::size_t bank = 0; bank < orphen::ported::sound::kBankCount; ++bank)
    {
      std::cout << "bank " << bank << " (SND.BIN resource "
                << orphen::ported::sound::kBootBankResources[bank] << "): ";
      if (!soundEngine_.bankLoaded(bank))
      {
        std::cout << "not loaded\n";
        continue;
      }
      std::cout << soundEngine_.bank(bank).usedProgramCount() << " programs\n";
    }

    // The eight music slots, in the order FUN_00206840 walks them.
    std::cout << "music tables:";
    for (std::size_t category = 0; category < orphen::ported::sound::kMusicCategoryCount; ++category)
    {
      std::cout << " cat" << category << "=" << soundEngine_.musicRecordCount(category);
    }
    std::cout << '\n';
    for (const auto &entry : soundEngine_.musicLog())
    {
      std::cout << "slot " << entry.slot << " (cat " << entry.category << ") request 0x" << std::hex
                << entry.request << std::dec << " index " << entry.index << " -> SND.BIN resource "
                << entry.sndResource << " vol " << static_cast<int>(entry.volume) << "  "
                << entry.outcome << '\n';
    }
    for (std::size_t slot = 0; slot < orphen::ported::sound::kMusicSlotCount; ++slot)
    {
      const auto &player = soundEngine_.musicSlot(slot);
      if (!player.hasSequence())
      {
        continue;
      }
      std::cout << "slot " << slot << " track: loops taken " << player.loopsTaken()
                << ", end of track " << (player.reachedEndOfTrack() ? "reached" : "not reached")
                << (player.desynced() ? ", DESYNCED" : "")
                << ", fader " << player.fader() << ", "
                << (player.playing() ? "playing" : "stopped") << '\n';
    }
    // FUN_00205938:90-113's effect bus. One setting for all eight slots, which
    // is why this is a line rather than a column.
    {
      static const char *const kReverbModes[] = {"off",   "room", "studio A",   "studio B",
                                                 "studio C", "hall", "space echo", "echo",
                                                 "delay", "pipe"};
      const int preset = soundEngine_.reverbPreset();
      const std::uint16_t depth = soundEngine_.reverbDepth();
      std::cout << "reverb: type " << preset << " (" << kReverbModes[preset] << "), depth "
                << depth << " -> effect volume 0x" << std::hex << (depth << 8) << std::dec
                << '\n';
    }
    for (const auto &entry : soundEngine_.musicEventLog())
    {
      std::cout << "frame " << entry.frame << " music slot " << entry.slot << " " << entry.action
                << " speed " << entry.speed << " fader " << entry.fader
                << " (SND.BIN resource " << entry.sndResource << ")\n";
    }

    if (soundEngine_.cueLog().empty())
    {
      std::cout << "no cues were requested\n";
    }
    for (const auto &entry : soundEngine_.cueLog())
    {
      std::cout << "frame " << entry.frame << " cue " << entry.cue
                << " -> bank " << static_cast<int>(entry.bank)
                << " program " << static_cast<int>(entry.program)
                << " note " << static_cast<int>(entry.note)
                << (entry.distance >= 0.0f
                        ? " dist " + std::to_string(entry.distance) + " src(" +
                              std::to_string(entry.sourceX) + "," + std::to_string(entry.sourceY) +
                              "," + std::to_string(entry.sourceZ) + ") ear(" +
                              std::to_string(entry.listenerX) + "," + std::to_string(entry.listenerY) +
                              "," + std::to_string(entry.listenerZ) + ")"
                        : std::string())
                << " vol " << static_cast<int>(entry.volumeLeft) << '/'
                << static_cast<int>(entry.volumeRight)
                << " -> waveform " << entry.waveform << ", " << entry.samples
                << " samples at " << static_cast<int>(entry.sampleRate) << " Hz"
                << "  " << entry.outcome << '\n';
    }
    std::cout << "=== end sound report ===\n";
  }


  // --battle-report. See ported/battle/battle_trace.h for why this exists in
  // place of the game's own HUD.
  void PortRuntime::printBattleReport() const
  {
    using namespace orphen::ported::battle;
    const auto &tables = battleParty_.tables();
    const auto hex = [](std::uint32_t value, int width) {
      std::ostringstream out;
      out << "0x" << std::hex << std::setw(width) << std::setfill('0') << value;
      return out.str();
    };

    std::cout << "\n=== battle report ===\n";
    std::cout << "mode: DAT_003555d3=" << (DAT_003555d3_groupEScene_ ? 1 : 0)
              << " sGpffffb052=" << hex(battleParty_.sGpffffb052(), 4)
              << " (bit 0 = running)"
              << "  DAT_00354ebc=" << battleParty_.DAT_00354ebc_memberCount()
              << " DAT_00354ebe=" << battleParty_.DAT_00354ebe_playerSlot() << "\n";
    // DAT_0032536C. Ten of the twenty-eight modules in PTR_LAB_003252B8 install
    // the DAT_003253C0 marker targeting from their load hook; only module 10's
    // per-frame hook is ported, so say which one this scene took and whether it
    // was reached.
    std::cout << "scene module: ";
    if (DAT_0032536c_sceneModule_ < 0)
    {
      std::cout << "none (descriptor +0x02 is -1)\n";
    }
    else
    {
      std::cout << DAT_0032536c_sceneModule_ << " (PTR_LAB_003252B8), marker targeting "
                << (battleParty_.DAT_00354ec0_markerTable() != 0 ? "installed" : "off");
      if (sceneModuleReported_)
      {
        const bool walkHome = DAT_0032536c_sceneModule_ == 4 || DAT_0032536c_sceneModule_ == 11 ||
                              DAT_0032536c_sceneModule_ == 14 || DAT_0032536c_sceneModule_ == 15 ||
                              DAT_0032536c_sceneModule_ == 16 || DAT_0032536c_sceneModule_ == 19 ||
                              DAT_0032536c_sceneModule_ == 20;
        std::cout << (walkHome ? ", walk-home hook" : ", per-frame hook not ported");
      }
      std::cout << "\n";
    }
    if (battleTrace_.partyBuiltFrame() != 0)
    {
      std::cout << "  party built on frame " << battleTrace_.partyBuiltFrame()
                << ", battle started on frame " << battleTrace_.battleStartedFrame() << "\n";
    }
    else
    {
      std::cout << "  the scene never called 0xBD method 3; no battle was built\n";
    }

    // The loadout, resolved end to end. This is the line the whole slice is
    // about: which button ends up firing which spell, and through which of
    // FUN_002462c8's five action pairs.
    static constexpr const char *kButtonNames[3] = {"Triangle", "Circle  ", "Cross   "};
    struct MaskField
    {
      std::uint32_t trigger;
      std::uint32_t held;
      const char *actions;
    };
    // DAT_003437b8, the spell rows of the inventory: what the Equip screen
    // would offer. An equipped spell is not counted here.
    std::cout << "spells held (DAT_003437b8[1..0xE]):";
    for (std::uint32_t itemId = 1; itemId <= 0xE; ++itemId)
    {
      std::cout << ' ' << static_cast<int>(sceneScript_.state().DAT_003437b8_itemCounts[itemId]);
    }
    std::cout << "\n";
    // FUN_002432d8:67 reads the player's row through FUN_002298D0 on party
    // record 0's class: row 0 for Orphen, row 3 for Sephy.
    const int loadoutRow = orphen::ported::entity::FUN_002298d0_character_class(
        tables.read<std::int16_t>(BattleTables::partyRecord(0) + record::kClass00));
    std::cout << "loadout (DAT_003437a0 row " << loadoutRow << ", the player):\n";
    for (std::uint32_t slot = 0; slot < 3; ++slot)
    {
      const auto loadout = battleParty_.DAT_003437a0_loadout();
      const std::size_t loadoutAt = static_cast<std::size_t>(loadoutRow) * 3 + slot;
      const std::uint8_t itemId = loadoutAt < loadout.size() ? loadout[loadoutAt] : 0;
      std::cout << "  slot " << slot << " " << kButtonNames[slot] << " "
                << hex(kDAT_0031d168_slotButtons[slot], 2) << "  item " << hex(itemId, 2);
      if (itemId == 0)
      {
        std::cout << " (empty)\n";
        continue;
      }
      std::cout << " \"" << itemDatabase_.FUN_00229688_name(itemId) << "\"";
      const std::int8_t kind = tables.read<std::int8_t>(kDAT_0031da2e_kinds + slot);
      const char *pair = "?";
      std::uint32_t field = 0;
      if (kind == 0) { pair = "0x86 -> 0x84/0x85 (states 107 -> 105/106)"; field = mask::kTriggerAttack04; }
      else if (kind >= 1) { pair = "0x8A -> 0x8B (states 111 -> 112)"; field = mask::kTriggerSpellA0c; }
      else if (kind == -1) { pair = "0x8E -> 0x8F (states 115 -> 116)"; field = mask::kTriggerSpellC1c; }
      else { pair = "0x8C -> 0x8D (states 113 -> 114)"; field = mask::kTriggerSpellB14; }
      const std::uint32_t maskWord =
          tables.read<std::uint32_t>(BattleTables::buttonMask(0) + field);
      // The element block is packed over non-empty slots, so this only lines
      // up with `slot` while every slot has an item -- which the shipped
      // loadout does. Printed so --spell-power-scale can be seen to land.
      const std::uint32_t elementBlock =
          BattleTables::partyRecord(0) + orphen::ported::battle::record::kSpellBlock18 +
          slot * 4;
      std::cout << " kind=" << static_cast<int>(kind) << " mask+" << hex(field, 2) << "="
                << hex(maskWord, 2) << " " << pair << " element "
                << hex(tables.read<std::uint16_t>(elementBlock), 4) << " power "
                << static_cast<int>(tables.read<std::uint8_t>(elementBlock + 2))
                << " effect type "
                << hex(tables.read<std::uint16_t>(kDAT_0031da3a_effectTypes + slot * 2), 4)
                << "\n";
    }
    std::cout << "  Square   " << hex(kDAT_0031d174_guardButton, 2)
              << "  the shield, mask+24="
              << hex(tables.read<std::uint32_t>(BattleTables::buttonMask(0) + mask::kTriggerGuard24), 2)
              << " 0x90 -> 0x91 (states 117 -> 118)\n";

    std::cout << "party records built:\n";
    for (std::int32_t member = 0; member < battleParty_.DAT_00354ebc_memberCount(); ++member)
    {
      const std::uint32_t recordBase = BattleTables::partyRecord(static_cast<std::uint32_t>(member));
      const std::uint32_t controlBase = BattleTables::controlBlock(static_cast<std::uint32_t>(member));
      std::cout << "  member " << member
                << " class=" << tables.read<std::int16_t>(recordBase + record::kClass00)
                << " entity slot=" << battleParty_.entitySlotAt(controlBase + control::kEntity08)
                << " action=" << hex(tables.read<std::uint8_t>(controlBase + control::kCurrentAction0f), 2)
                << " target=" << tables.read<std::int16_t>(controlBase + control::kTarget2c);
      const std::int32_t reportSlot = battleParty_.entitySlotAt(controlBase + control::kEntity08);
      if (reportSlot >= 0)
      {
        const auto &reportEntity = entityPool_.slot(static_cast<std::size_t>(reportSlot));
        // FUN_00249610:84 stops the whole update when +0x12A minus +0xBE falls
        // below 1, so a member whose stats never loaded looks exactly like a
        // dead one. Printed because that is the failure it is easiest to
        // mistake for the state machine not working.
        std::cout << " hp=" << reportEntity.staggerTimer12a << "/" << reportEntity.maxHitPoints128
                  << " +0x95=" << static_cast<int>(reportEntity.byte95)
                  << " state=" << hex(reportEntity.state60, 4);
      }
      std::cout << "\n";
    }

    std::cout << "player action timeline (frames where something changed):\n";
    for (const auto &sample : battleTrace_.samples())
    {
      std::cout << "  f=" << sample.frame << " pad=" << hex(sample.heldPad, 4)
                << " pending=" << hex(sample.pendingAction, 2)
                << " action=" << hex(sample.currentAction, 2)
                << " state=" << hex(sample.state, 4) << " charge=" << sample.charge
                << " target=" << sample.target << " slot=" << static_cast<int>(sample.selectedSlot)
                << " anim=" << hex(sample.animation, 2) << " face=" << sample.facingDegrees
                << " bearing=" << sample.targetBearingDegrees << " blade=" << sample.bladeLength
                << " ring=" << sample.ringScale << " hitfx=" << sample.hitEffectScale
                << " cd=[";
      for (std::size_t i = 0; i < sample.cooldowns.size(); ++i)
      {
        std::cout << (i ? "," : "") << sample.cooldowns[i];
      }
      std::cout << "]\n";
    }
    if (battleTrace_.samples().empty())
    {
      std::cout << "  (nothing ran: battle mode never engaged)\n";
    }

    if (!battleTrace_.unportedStates().empty())
    {
      std::cout << "states reached whose handler is not ported in this slice:\n";
      for (const auto &[state, hits] : battleTrace_.unportedStates())
      {
        std::cout << "  state " << (state & 0xBFFF) << " (raw " << hex(state, 4) << ") hits=" << hits
                  << "\n";
      }
    }

    printEncounterReport();
    std::cout << "=== end battle report ===\n";
  }

  // FUN_0023f318's table, as it stands right now: what the scene shipped, and
  // which records actually have an entity behind them. A target the player can
  // aim at is a row with an entity, an id below 0x50 and hit points left.
  void PortRuntime::printEncounterReport() const
  {
    using namespace orphen::ported::battle;
    if (!battleEncounter_.available())
    {
      std::cout << "encounter table: this scene ships none (script header word 7 entry 0 is zero)\n";
      return;
    }
    const std::int32_t count = battleEncounter_.DAT_00354eba_actorCount();
    std::cout << "encounter table: DAT_00354eb4=0x" << std::hex
              << battleEncounter_.DAT_00354eb4_actorArray() << std::dec
              << " DAT_00354eba=" << count << " master script=0x" << std::hex
              << battleEncounter_.DAT_0031dbd8_masterScript() << std::dec << "\n";
    for (std::int32_t index = 0; index < count; ++index)
    {
      const std::uint32_t at = battleEncounter_.record(static_cast<std::size_t>(index));
      const std::int32_t slot = battleEncounter_.entitySlot(at);
      const std::uint8_t id = battleEncounter_.read<std::uint8_t>(at + actor::kId00);
      std::cout << "  [" << index << "] id=0x" << std::hex << static_cast<int>(id) << std::dec
                << (id < kFirstFriendlyId ? " enemy" : " party") << " entity=" << slot;
      if (slot >= 0)
      {
        const auto &entity = entityPool_.slot(static_cast<std::size_t>(slot));
        std::cout << " type=0x" << std::hex << entity.typeId00 << std::dec
                  << " hp=" << static_cast<std::int16_t>(entity.staggerTimer12a);
      }
      std::cout << " action=0x" << std::hex
                << static_cast<int>(battleEncounter_.read<std::uint8_t>(at + actor::kCurrentAction0f))
                << std::dec
                << " target=" << battleEncounter_.read<std::int16_t>(at + actor::kTarget2c)
                << " script=0x" << std::hex
                << battleEncounter_.read<std::uint32_t>(at + actor::kScriptPc30) << std::dec << "\n";
    }
    std::cout << "  live enemies: " << battleEncounter_.FUN_0023f080_living_enemy_count(entityPool_)
              << " of " << battleEncounter_.FUN_0023eff8_enemy_count(entityPool_) << " bound\n";
    if (battleEncounter_.FUN_0023eff8_enemy_count(entityPool_) == 0)
    {
      // Named rather than left as a silent gap. An enemy binds itself through
      // FUN_0023f8b8 from its own state 0, off the +0x95 that FUN_0025eb48
      // stamped from the placement record's +0x0F byte -- so an empty table
      // here means either the scene has no group-2 placements in the 0x1E..0x31
      // range or their ids do not line up with the encounter data.
      std::cout << "  nothing bound: no group-2 placement carried an actor id this "
                   "table names (FUN_0025eb48 -> +0x95 -> FUN_0023f8b8)\n";
    }
    if (!battleTrace_.unboundBattleActors().empty())
    {
      // FUN_0023F8B8 walks every group and, finding no record, bumps its own
      // DAT_0031D17B counter and hands back a scratch block. That is not an
      // error: a scene's tagged placements outnumber its encounter records --
      // s14_e012 has sixteen elemental damage zones all tagged 0x7D and nothing
      // claims them -- so this is the same tally the original keeps.
      std::map<std::uint8_t, std::size_t> byId;
      for (const auto id : battleTrace_.unboundBattleActors())
      {
        ++byId[id];
      }
      std::cout << "  tagged entities with no record:";
      for (const auto &entry : byId)
      {
        std::cout << " 0x" << std::hex << static_cast<int>(entry.first) << std::dec << " x"
                  << entry.second;
      }
      std::cout << '\n';
    }

    // The master battle script, which is what installs the per-actor AI and
    // arms the target display. Its second half -- stepping those actor scripts
    // -- is not ported, so a record with a script offset here is one the port
    // has installed and is not running.
    std::cout << "  master script pc=0x" << std::hex << battleEncounter_.DAT_0031dbd8_pc()
              << std::dec << " countdown=" << battleEncounter_.sGpffffb054_countdown();
    if (battleEncounter_.masterHalted())
    {
      std::cout << " HALTED on VM opcode " << static_cast<int>(battleEncounter_.masterHaltOpcode())
                << " at 0x" << std::hex << battleEncounter_.masterHaltOffset() << std::dec;
    }
    std::cout << "\n  per-actor VM: " << battleActionsRequested_ << " orders taken, "
              << battleActionsRefused_ << " bounced by the busy bit";
    if (battleEncounter_.actorHalted())
    {
      std::cout << " -- HALTED on VM opcode "
                << static_cast<int>(battleEncounter_.actorHaltOpcode()) << " at 0x" << std::hex
                << battleEncounter_.actorHaltOffset() << std::dec;
    }
    std::cout << "\n";
    std::cout << "  camera splines: " << battleEncounter_.DAT_00354fb0_cameraSplineCount()
              << " pairs, playing #" << battleParty_.DAT_00354fb2_spline() << " at "
              << battleParty_.DAT_00355c88_splinePosition() << "/"
              << battleParty_.DAT_00355c8c_splineDuration() << " dwell "
              << battleParty_.DAT_00355ca8_splineDwell() << "\n";

    printTargetDisplayReport();
  }

  // FUN_002334E8's block and what FUN_00233818 makes of it. Printed even when
  // the readout is down, because "no row for this type" and "the display never
  // opened" look the same from the outside otherwise.
  void PortRuntime::printTargetDisplayReport() const
  {
    const auto &record = battleParty_.DAT_005715b8_targetDisplay();
    std::cout << "target readout: DAT_00354e90=" << battleParty_.DAT_00354e90_displayedTarget()
              << " timer=" << battleParty_.DAT_00354e96_displayTimer();
    if (record.DAT_005715e0_name.empty())
    {
      std::cout << "  (no row; nothing drawn)\n";
      return;
    }
    std::cout << "  \"" << record.DAT_005715e0_name << "\" \""
              << record.DAT_00571660_hitPoints << "\"\n";
    static constexpr std::array<const char *, 5> kArmNames{"lightning", "fire", "wind", "dark",
                                                           "ice"};
    for (std::size_t arm = 0; arm < kArmNames.size(); ++arm)
    {
      const int element = orphen::ported::battle::kDAT_0031c240_elements[arm];
      const auto value = static_cast<int>(static_cast<std::int8_t>(
          record.DAT_005715d0_effectiveness[static_cast<std::size_t>(element)]));
      int pips = 0;
      if (value != 0)
      {
        pips = value > 0x22 ? (value < 0x4B ? 2 : 3) : 1;
      }
      std::cout << "  arm " << arm << " element " << element << " " << kArmNames[arm]
                << " effectiveness=" << value << " pips=" << pips << " clut bank "
                << orphen::ported::battle::kDAT_0031c250_clutBanks[arm] << "\n";
    }
    std::cout << "  " << battleParty_.targetDisplayQuads().size() << " pip quads, "
              << battleParty_.targetDisplaySprites().size() << " caption glyphs\n";
  }

  void PortRuntime::printExitReports() const
  {
    // The load-time script report is a load inventory. When frames have run it
    // is worth printing again, because the per-frame entry and the object-script
    // slots reach opcodes the load-time entries never do.
    if (printScriptReport_ && frameCount_ > 0)
    {
      std::cout << "(after " << frameCount_ << " frames)";
      printScriptReport();
    }
    // Same reasoning as the script report: the load-time listing only covers
    // what the scene bootstrap spawned, and a cutscene spawns more as it runs.
    if (printModelReport_ && frameCount_ > 0)
    {
      std::cout << "(after " << frameCount_ << " frames)\n";
      printEntityModelBindings();
    }
    // The pose report's other call site runs at load time, which for a slot a
    // cutscene fills much later prints whatever the slot held before -- or
    // nothing at all. What the pose looks like *after* the frames have run is
    // the question it exists to answer.
    if (poseReportSlot_ >= 0 && frameCount_ > 0)
    {
      std::cout << "(after " << frameCount_ << " frames)\n";
      printPoseReport(static_cast<std::size_t>(poseReportSlot_));
    }
    if (printSoundReport_)
    {
      printSoundReport();
    }
    if (printActorReport_)
    {
      printActorReport();
    }
    if (printInventoryReport_)
    {
      printInventoryReport();
    }
    if (printBattleReport_)
    {
      printBattleReport();
    }
    if (printRenderReport_)
    {
      printRenderReport();
    }
  }

  // Parses every grp record in the loaded bundle and prints what came out.
  //
  // This exists because the counts are externally checkable: the offline
  // extractor writes them into the second line of each
  // out/target_all/<scene>/grp_*.obj, so an agreeing report means the port and
  // a tool written from a different reading of the format independently landed
  // on the same numbers.
  // The texture-selector histogram a model's passes add up to, in the terms
  // printEntityModelBindings already uses: `bound`/`bound+N` is the entity's
  // own slot, `gslotN` is a global cache slot named outright, `none` is 0xF.
  // On a grp record this is the only way to ask which global page a mesh wants
  // without first finding an entity to hang it on.
  std::string texturePassHistogram(const orphen::ported::model::Psc3Model &model)
  {
    std::map<std::string, std::size_t> selectors;
    for (const auto &primitive : model.primitives)
    {
      if (primitive.skipped())
      {
        continue;
      }
      const bool boundSlotForm = (primitive.flags & 0x0800u) != 0;
      for (const std::int16_t index : primitive.subdrawIndices)
      {
        if (index < 0 || static_cast<std::size_t>(index) >= model.subdraws.size())
        {
          continue;
        }
        const std::uint16_t selector = model.subdraws[index].textureSlot();
        std::ostringstream key;
        if (selector == 0)
        {
          key << "bound";
        }
        else if (selector == 0xF)
        {
          key << "none";
        }
        else if (boundSlotForm)
        {
          key << "bound+" << selector;
        }
        else
        {
          key << "gslot" << (selector - 1);
        }
        ++selectors[key.str()];
      }
    }
    std::ostringstream text;
    bool first = true;
    for (const auto &entry : selectors)
    {
      text << (first ? "" : " ") << entry.first << ":" << entry.second;
      first = false;
    }
    return text.str();
  }

  void PortRuntime::printModelReport() const
  {
    const auto *resources = mapViewer_.loadedSceneResources();
    if (resources == nullptr)
    {
      std::cout << "[models] no scene bundle loaded\n";
      return;
    }

    std::cout << "[models] grp records in " << mapViewer_.loadedSourceDescription() << '\n';
    std::size_t parsed = 0;
    std::size_t failed = 0;
    for (const auto &record : resources->records())
    {
      if (record.category != orphen::harness::kGrpCategory)
      {
        continue;
      }

      const std::vector<std::uint8_t> decoded = resources->decodeRecord(record);
      if (!orphen::ported::model::hasPsc3Magic(decoded))
      {
        std::cout << "  grp_" << std::hex << std::setw(4) << std::setfill('0') << record.resourceId
                  << std::dec << std::setfill(' ') << "  not PSC3, skipped\n";
        continue;
      }

      const orphen::ported::model::Psc3Model model = orphen::ported::model::loadPsc3Model(decoded);
      std::cout << "  grp_" << std::hex << std::setw(4) << std::setfill('0') << record.resourceId
                << std::dec << std::setfill(' ');
      if (!model.valid)
      {
        ++failed;
        std::cout << "  PARSE FAILED: " << model.diagnostic << '\n';
        continue;
      }

      ++parsed;
      std::cout << "  submeshes=" << model.submeshes.size()
                << " verts=" << model.vertices.size()
                << " prims=" << model.primitives.size()
                << " (skip " << model.skippedPrimitives << ")"
                << " subdraws=" << model.subdraws.size()
                << " normals=" << model.normals.size()
                << " passes=" << model.texturedPasses << "/" << model.untexturedPasses
                << " roots=" << model.rootBones.size()
                << " boned=" << model.boneOrder.size()
                << " orphans=" << model.unreachableBones
                << " bounds=(" << model.bounds.min.x << "," << model.bounds.min.y << ","
                << model.bounds.min.z << ")..(" << model.bounds.max.x << "," << model.bounds.max.y
                << "," << model.bounds.max.z << ")"
                << "  passes={" << texturePassHistogram(model) << "}\n";
    }
    std::cout << "[models] parsed=" << parsed << " failed=" << failed << '\n';

    printEntityModelBindings();
    if (poseReportSlot_ >= 0)
    {
      printPoseReport(static_cast<std::size_t>(poseReportSlot_));
    }
  }

  // One entity's palette, bone by bone, against an unfiltered rebuild of it.
  //
  // Three palettes are in play and only one of them is drawn:
  //
  //   live        SceneObjectView::bonePalette, built by attachModel through
  //               FUN_0020d188's stateful filter at entity +0xAC. This is what
  //               the renderer poses with.
  //   unfiltered  the same pose column, composed straight from the sampled
  //               keys with no filter and no override.
  //   first       the column FUN_00225c90 would pick for the entity's *animation
  //               id*, which is what --model-report's bbox uses.
  //
  // live vs unfiltered isolates the filter. unfiltered vs first isolates the
  // column. Reporting both separately is the point -- a divergence that shows up
  // in one and not the other says which half to go and read.

  std::string PortRuntime::consumePendingSnapshotImagePath()
  {
    std::string path;
    path.swap(pendingSnapshotImagePath_);
    return path;
  }

  // 'G'. Everything one frame of the pose pipeline decided, in a form that can
  // be pasted into a bug report.
  //
  // This exists because the interesting failures in this port are the ones that
  // only appear when the scene is *played*: the script reaches them carrying
  // state an armed stream never builds, so there is no frame number to point
  // --screenshot at. What goes in follows the same rule as the other reports --
  // values the original also has, named by the field they came from, so a line
  // can be checked against an EE dump rather than believed.
  void PortRuntime::writeDiagnosticSnapshot()
  {
    std::ostringstream out;
    out << std::fixed << std::setprecision(3);
    out << "=== orphen snapshot: frame " << frameCount_ << " ===\n";

    out << "camera eye=(" << fieldCamera_.pose().eye.x << "," << fieldCamera_.pose().eye.y << ","
        << fieldCamera_.pose().eye.z << ") target=(" << fieldCamera_.pose().target.x << ","
        << fieldCamera_.pose().target.y << "," << fieldCamera_.pose().target.z << ")"
        << " yaw=" << fieldCamera_.yawRadians() << " pitch=" << fieldCamera_.pitchRadians()
        << " roll=" << fieldCamera_.uGpffffb6dc_roll()
        << " zoom=" << fieldCamera_.fGpffffb6e8_zoomLog2() << "\n";

    // The same ids the SCR SUBPROC DISP overlay prints, so a snapshot lines up
    // against a screenshot of the overlay.
    {
      const auto &state = sceneScript_.state();
      out << "subprocs:";
      for (std::size_t slot = 0; slot < orphen::ported::script::SceneScriptState::kGeneralSlotCount;
           ++slot)
      {
        const std::uint32_t offset = state.DAT_00355cf4_objectScriptSlots[slot];
        if (offset != 0)
        {
          out << "  " << slot << "[" << sceneScript_.subprocIdAt(offset) << "]@0x" << std::hex
              << offset << std::dec;
        }
      }
      out << "\n";
    }

    // The whole VU1 lighting block as the draw paths read it this frame, in the
    // microprogram's own 0..255 byte units. FUN_00200e38 rewrites the scene
    // light and the ambient every frame out of whatever 0x97 last wrote, and
    // s01_e012 ping-pongs a colour ramp into it, so a still frame is the only
    // way to see which end of the ramp a screenshot caught. `points` is the
    // compacted DAT_00343888 list the map path runs per vertex.
    {
      const auto &lighting = mapViewer_.sceneLighting();
      out << "lighting active=" << (lighting.active ? 1 : 0)
          << " ambient=(" << lighting.ambient[0] << "," << lighting.ambient[1] << ","
          << lighting.ambient[2] << ")";
      for (int index = 0; index < orphen::ported::render::SceneLighting::kLightCount; ++index)
      {
        out << " L" << index << "=(" << lighting.lightColour[index][0] << ","
            << lighting.lightColour[index][1] << "," << lighting.lightColour[index][2] << ")"
            << "d=(" << lighting.lightDirection[index].x << ","
            << lighting.lightDirection[index].y << "," << lighting.lightDirection[index].z << ")";
      }
      out << "\n";
      out << "lighting points=" << lighting.pointLightCount
          << " directional=" << lighting.directionalPointLights << "\n";
      for (int index = 0; index < lighting.pointLightCount; ++index)
      {
        const auto &light = lighting.pointLights[index];
        out << "  point slot=" << light.tableSlot
            << " pos=(" << light.position.x << "," << light.position.y << "," << light.position.z
            << ") r=" << light.radius
            << " colour=(" << light.colour[0] << "," << light.colour[1] << "," << light.colour[2]
            << ")\n";
      }
    }

    EntityModelStore &store = const_cast<EntityModelStore &>(modelStore_);

    // `span` is the posed mesh's bounding box and `bind` the same model's
    // unposed one. Their ratio is what separates an animation from a palette
    // that has come apart, and sorting on it puts the broken entity at the top
    // of the report instead of somewhere in the middle of sixty static props.
    struct Row
    {
      std::size_t slot = 0;
      float ratio = 0.0f;
      std::string line;
      std::string bones;
    };
    std::vector<Row> rows;

    for (const auto &view : mapViewer_.sceneObjectViews())
    {
      const auto &entity = entityPool_.slot(view.slot);
      Row row;
      row.slot = view.slot;

      std::ostringstream line;
      line << std::fixed << std::setprecision(3);
      line << "  slot=" << view.slot << " type=0x" << std::hex << entity.typeId00 << std::dec;

      const EntityModelBinding *binding = store.bindingForTypeId(entity.effectiveTypeId());
      if (binding != nullptr)
      {
        line << " grp_" << std::hex << std::setw(4) << std::setfill('0') << binding->meshId
             << std::dec << std::setfill(' ');
      }

      line << " anim=" << entity.animationA0 << " col=" << entity.poseColumnAc
           << " prev=" << entity.previousPoseColumnAe << " blend=" << entity.animationBlend13c
           << " keyTicks=" << entity.keyframeTicksA6 << std::hex << " +04=0x" << entity.halfword04
           << " +06=0x" << entity.flags06 << " +08=0x" << entity.halfword08 << std::dec
           << " parent=" << entity.parentSlot192 << " bone="
           << static_cast<int>(entity.attachBone194) << " state=" << entity.state60 << " pos=("
           << view.worldOrigin.x << "," << view.worldOrigin.y << "," << view.worldOrigin.z << ")";
      // What the draw is handed for colour and alpha: +0x134 (0 = opaque), the
      // +0x138 hit-flash add, and the bound texture slot with what is resident
      // in it. A see-through model is one of these, or a pass's own alpha --
      // which the "renderer" section below reports.
      line << " fade134=" << static_cast<unsigned>(view.fadeLevel) << std::hex << " flash138=0x"
           << view.fadeColor138 << std::dec << " tex=" << view.textureSlot;
      if (view.textureSlot >= 0 &&
          static_cast<std::size_t>(view.textureSlot) < orphen::ported::resource::kTextureSlotCount)
      {
        const auto &resident = store.textureSlots().slot(static_cast<std::size_t>(view.textureSlot));
        line << "(" << std::hex << "0x" << resident.DAT_003429a8_residentId << std::dec;
        if (binding != nullptr && binding->textureId != 0 &&
            resident.DAT_003429a8_residentId != binding->textureId)
        {
          line << " WANTS 0x" << std::hex << binding->textureId << std::dec;
        }
        line << ")";
      }

      if (binding != nullptr && binding->model != nullptr && !view.bonePalette.empty())
      {
        const auto &model = *binding->model;
        orphen::ported::psm2::Bounds3 posed;
        orphen::ported::psm2::Bounds3 bind;
        for (const auto &vertex : model.vertices)
        {
          const std::size_t bone =
              vertex.boneIndex < view.bonePalette.size() ? vertex.boneIndex : 0u;
          orphen::ported::psm2::includePoint(
              posed, orphen::ported::model::transformPoint(vertex.position, view.bonePalette[bone]));
          orphen::ported::psm2::includePoint(bind, vertex.position);
        }
        const float posedSpan = std::max({posed.max.x - posed.min.x, posed.max.y - posed.min.y,
                                          posed.max.z - posed.min.z});
        const float bindSpan = std::max({bind.max.x - bind.min.x, bind.max.y - bind.min.y,
                                         bind.max.z - bind.min.z});
        line << " span=" << posedSpan << " bind=" << bindSpan;
        if (bindSpan > 0.0f)
        {
          row.ratio = posedSpan / bindSpan;
          line << " ratio=" << row.ratio;
          // Skinning moves a mesh around; a legitimate pose in this game reaches
          // about 2x its bind box (slot 16's grp_00a6 sits at 1.95). Past three
          // is not an animation.
          //
          // The bind span has to be real for the ratio to mean anything. A rope
          // (grp_001e, the bandana) is authored with every bone stacked at the
          // origin and takes its shape from the simulation, so its bind box is
          // 0.044 and the ratio reads 6 while the pose is correct to 4 mm
          // against hardware. Sort by it, but do not accuse it.
          if (row.ratio > 3.0f && bindSpan > 0.1f)
          {
            line << "  <<< DEFORMED";
          }
        }

        // The bone table, for the entities where this class of bug lives: an
        // attached one, whose root comes out of another entity's palette, and
        // whatever it is attached to. Origins are relative to bone 0 so they can
        // be diffed against 0x00357E00 + slot * 0xA80 in an EE dump without
        // having to subtract a world position first.
        const bool attached = entity.parentSlot192 >= 0;
        bool isParent = false;
        for (const auto &other : mapViewer_.sceneObjectViews())
        {
          if (entityPool_.slot(other.slot).parentSlot192 == static_cast<std::int16_t>(view.slot))
          {
            isParent = true;
            break;
          }
        }
        if (attached || isParent || row.ratio > 3.0f)
        {
          std::ostringstream bones;
          bones << std::fixed << std::setprecision(3);
          bones << "    bones (origin relative to bone 0, then axis length):\n";
          for (std::size_t bone = 0; bone < view.bonePalette.size(); ++bone)
          {
            const auto &m = view.bonePalette[bone];
            const auto &r = view.bonePalette[0];
            const float scale =
                std::sqrt(m[0] * m[0] + m[1] * m[1] + m[2] * m[2]);
            bones << "      " << std::setw(2) << bone << " (" << std::setw(7) << m[12] - r[12]
                  << "," << std::setw(7) << m[13] - r[13] << "," << std::setw(7) << m[14] - r[14]
                  << ")  scale=" << scale << "\n";
          }
          row.bones = bones.str();
        }
      }
      line << "\n";
      row.line = line.str();
      rows.push_back(std::move(row));
    }

    std::stable_sort(rows.begin(), rows.end(),
                     [](const Row &a, const Row &b) { return a.ratio > b.ratio; });

    out << "draw list (" << rows.size()
        << " entries, worst posed/bind ratio first; a rope bind box is collapsed"
           " so its ratio runs high while posed correctly):\n";
    for (const auto &row : rows)
    {
      out << row.line;
    }
    for (const auto &row : rows)
    {
      if (!row.bones.empty())
      {
        out << "  slot " << row.slot << " bone detail:\n" << row.bones;
      }
    }

    // What the last *rendered* frame actually drew each model with. Empty on a
    // headless run. `alpha` is the per-pass vertex alpha after the fade and the
    // pass's own ABE value; `slots` is every texture slot a pass sampled, since
    // a subdraw can name a global slot rather than the bound one.
    {
      const auto &probes = mapViewer_.entityDrawProbes();
      out << "renderer (last drawn frame, " << probes.size() << " models):\n";
      for (const auto &probe : probes)
      {
        out << "  slot=" << probe.slot << " type=0x" << std::hex << probe.typeId << std::dec
            << " fadeAlpha=" << probe.fadeAlpha << " bound=" << probe.boundSlot
            << (probe.boundTextureUploaded ? "" : "(NO GL TEXTURE)") << " passes=" << probe.passes
            << " blended=" << probe.blendedPasses << " untextured=" << probe.untexturedPasses
            << " missingTex=" << probe.missingTexturePasses << " alpha=" << probe.minPassAlpha
            << ".." << probe.maxPassAlpha << " slots=";
        bool first = true;
        for (const auto &[slot, count] : probe.passSlots)
        {
          out << (first ? "" : ",") << slot << "x" << count;
          first = false;
        }
        out << "\n";
      }
    }

    // DAT_003429a8 / DAT_00315a98: what each texture slot holds, and the cache
    // key that put it there. Slots 0..9 are the map's pages, 10..23 and 24..39
    // the two entity banks, 32+ the boot binds.
    {
      const auto &slots = store.textureSlots();
      out << "texture slots (gen=" << slots.generation() << "):";
      for (std::size_t slot = 0; slot < orphen::ported::resource::kTextureSlotCount; ++slot)
      {
        const auto &state = slots.slot(slot);
        if (!state.occupied())
        {
          continue;
        }
        out << "  " << slot << ":0x" << std::hex << state.DAT_003429a8_residentId << std::dec;
        if (state.DAT_00315a98_cacheKey != 0)
        {
          out << "/key" << state.DAT_00315a98_cacheKey;
        }
        if (state.texture.rgbaPixels.empty())
        {
          out << "(EMPTY)";
        }
      }
      out << "\n";
    }

    // The summon stage outlives the creature that set it up, so a stale mask or
    // fade here is state carried from an earlier scene.
    {
      auto &stage = orphen::ported::entity::DAT_0058bb00_summonStage();
      out << "summon stage: dimSet=";
      for (const std::uint32_t word : stage.DAT_0058bb00_dimSet())
      {
        out << std::hex << std::setw(8) << std::setfill('0') << word << std::dec
            << std::setfill(' ') << " ";
      }
      out << "creatureFade=" << stage.DAT_00355554_creatureFade()
          << " stageFade=" << stage.DAT_0035554c_stageFade()
          << " veil=" << static_cast<unsigned>(stage.DAT_00355550_veilAlpha())
          << " globalFadeCap=" << static_cast<unsigned>(DAT_00355700_globalFadeCap_) << "\n";
    }

    // A live entity that is *not* in the draw list was dropped by
    // FUN_0020c5a8's queue -- hidden, or deferred behind a parent that never
    // posed. Which of those it is matters, so the flags come along.
    out << "live but not drawn:";
    for (std::size_t slot = 0; slot < orphen::ported::entity::kEntitySlotCount; ++slot)
    {
      const auto &entity = entityPool_.slot(slot);
      if (entity.typeId00 <= 0)
      {
        continue;
      }
      bool drawn = false;
      for (const auto &view : mapViewer_.sceneObjectViews())
      {
        if (view.slot == slot)
        {
          drawn = true;
          break;
        }
      }
      if (!drawn)
      {
        out << "  " << slot << "(0x" << std::hex << entity.typeId00 << " +04=0x"
            << entity.halfword04 << " +08=0x" << entity.halfword08 << std::dec
            << " parent=" << entity.parentSlot192 << ")";
      }
    }
    // ---- the entity pool, laid out for a byte-level diff against an EE dump --
    //
    // Every field here is read straight out of `DAT_0058beb0 + slot * 0x1D8` in
    // a dump by `scripts/dump_ee_entities.py`, which prints these exact columns
    // in this exact order. `diff` the two and the divergence is the answer.
    //
    // Two columns are worth a caveat. `+6C` and `+70` carry the ground query's
    // winning / ANDed terrain flags in the original, but the port also uses
    // them as opcode 0x61's flag words, so they agree only for an entity whose
    // last write came from FUN_00227070. `+0A` is `primitive | (half << 14)`
    // and is the sharpest single field in the row: if it matches, the query
    // walked the same cell run to the same place.
    out << "\nentities (offsets are into the original's 0x1D8 record):\n";
    out << "slot  +00    +02    +04    +08  +0C        +0A     "
           "pos                              +4C      +54    +58    +5C      "
           "+60 +62  +64  +6C        +70        +74        +A0  +192\n";
    for (std::size_t slot = 0; slot < orphen::ported::entity::kEntitySlotCount; ++slot)
    {
      const auto &entity = entityPool_.slot(slot);
      if (entity.typeId00 == 0 && entity.halfword08 == 0 && entity.halfword04 == 0)
      {
        continue;
      }
      std::ostringstream row;
      row << std::fixed << std::setprecision(4);
      row << std::setw(4) << slot << " 0x" << std::hex << std::setw(4) << std::setfill('0')
          << static_cast<std::uint16_t>(entity.typeId00) << " 0x" << std::setw(4)
          << entity.descriptorFlags02 << " 0x" << std::setw(4) << entity.halfword04 << " 0x"
          << std::setw(4) << entity.halfword08 << " 0x" << std::setw(8) << entity.collisionFlags0c
          << std::dec << std::setfill(' ') << std::setw(7) << entity.groundPrimitive0a << " ("
          << std::setw(9) << entity.positionX20 << "," << std::setw(9) << entity.positionZ24 << ","
          << std::setw(9) << entity.positionY28 << ")" << std::setw(9) << entity.groundHeight4c
          << std::setw(7) << entity.radius54 << std::setw(7) << entity.height58 << std::setw(9)
          << entity.facingRadians5c << std::setw(4) << entity.state60 << std::setw(4)
          << entity.fadeRamp62 << std::setw(5) << entity.blockedBy64 << " 0x" << std::hex
          << std::setw(8) << std::setfill('0') << entity.flagWord6c << " 0x" << std::setw(8)
          << entity.flagWord70 << " 0x" << std::setw(8) << entity.rejectTerrainMask74 << std::dec
          << std::setfill(' ') << std::setw(5) << entity.animationA0 << std::setw(5)
          << entity.parentSlot192 << "\n";
      out << row.str();
    }

    // The two pieces of state that date a moment exactly, so a snapshot can be
    // matched to an EE dump instead of guessed at by eye. See "eeMemory.bin is
    // frame ~1091" in the README -- eyeballing the camera cost a whole session.
    {
      const auto &state = sceneScript_.state();
      out << "scheduler:";
      for (std::size_t channel = 0;
           channel < orphen::ported::script::SceneScriptState::kEventChannelCount; ++channel)
      {
        const auto &record = state.DAT_00571e40_eventChannels[channel];
        out << "  " << channel << "{cursor=0x" << std::hex << record.cursor << std::dec
            << " timer=" << record.timer << " consumed=" << record.consumed << "}";
      }
      out << "\n";
      out << "groups: DAT_003555d0=" << (DAT_003555d0_collisionGroupMoved_ ? 1 : 0)
          << " liveFrames=" << DAT_003555d0_liveFrames_ << " pushOuts=" << pushOutCount_ << "\n";
      out << "fade: in=0x" << std::hex << DAT_00571dc0_screenFade_.DAT_00571dc0_fadeInLevel()
          << " out=0x" << DAT_00571dc0_screenFade_.DAT_00571dd0_fadeOutLevel() << " overlay=0x"
          << mapViewer_.screenFadeRgb() << "/"
          << static_cast<unsigned>(mapViewer_.screenFadeAlpha()) << std::dec
          << " (last drawn frame)\n";
      // FUN_002025E0. sun=(x,y) is DAT_00354B98/9C in field pixels, -100 off
      // screen; brightness is the last read-back, intensity the flare's.
      const float *sunOffset = sceneScript_.state().DAT_00343a08_sunOffset;
      out << "lens flare: offset=(" << sunOffset[0] << ", " << sunOffset[1] << ", " << sunOffset[2]
          << ") sun=(" << DAT_00354b90_lensFlare_.DAT_00354b98_sunX() << ", "
          << DAT_00354b90_lensFlare_.DAT_00354b9c_sunY()
          << ") sample=" << mapViewer_.lensFlareSample().value_or(-1)
          << " brightness=" << DAT_00354b90_lensFlare_.DAT_00354b90_brightness()
          << " intensity=" << DAT_00354b90_lensFlare_.lastIntensity() << "\n";
    }

    out << "\n=== end snapshot ===\n";

    const std::string text = out.str();
    std::cout << text << std::flush;

    std::ostringstream name;
    name << "orphen_snapshot_" << frameCount_;
    const std::string stem = name.str();
    // std::ofstream, the way every other writer in the port does it -- the
    // framebuffer capture beside this one included.
    if (std::ofstream file(stem + ".txt", std::ios::binary); file)
    {
      file.write(text.data(), static_cast<std::streamsize>(text.size()));
      std::cout << "[snapshot] wrote " << stem << ".txt" << '\n';
    }
    pendingSnapshotImagePath_ = stem + ".ppm";
  }

  void PortRuntime::printPoseReport(std::size_t slot) const
  {
    const auto &entity = entityPool_.slot(slot);
    EntityModelStore &store = const_cast<EntityModelStore &>(modelStore_);
    const EntityModelBinding *binding = store.bindingForTypeId(entity.effectiveTypeId());
    if (binding == nullptr || binding->model == nullptr)
    {
      std::cout << "[pose] slot " << slot << " has no model\n";
      return;
    }
    const auto &model = *binding->model;

    const orphen::port::SceneObjectView *view = nullptr;
    for (const auto &candidate : mapViewer_.sceneObjectViews())
    {
      if (candidate.slot == slot)
      {
        view = &candidate;
        break;
      }
    }
    if (view == nullptr || view->bonePalette.empty())
    {
      std::cout << "[pose] slot " << slot << " is not in the published view list\n";
      return;
    }

    const std::uint16_t firstColumn = orphen::ported::model::firstPoseColumnForAnimation(
        model, model.blob, entity.animationA0);
    std::cout << "[pose] slot " << slot << " type=0x" << std::hex << entity.typeId00 << std::dec
              << " grp_" << std::hex << std::setw(4) << std::setfill('0') << binding->meshId
              << std::dec << std::setfill(' ') << "  bones=" << model.submeshes.size()
              << "  anim=" << entity.animationA0 << " poseColumn(+0xAC)=" << entity.poseColumnAc
              << " prev(+0xAE)=" << entity.previousPoseColumnAe
              << " firstColumnForAnim=" << firstColumn
              << "  blend(+0x13C)=" << entity.animationBlend13c
              << "  hidden(+0x168)="
              << [&] {
                   std::string list;
                   const auto &m = DAT_004a7e00_boneOverrides_[slot].mode168;
                   for (std::size_t b = 0; b < m.size(); ++b)
                   {
                     if (m[b] != 0)
                     {
                       list += std::to_string(b) + "(" + std::to_string(m[b]) + ") ";
                     }
                   }
                   return list.empty() ? std::string("none") : list;
                 }()
              << "  flags08=0x" << std::hex << entity.halfword08 << std::dec
              << std::fixed << std::setprecision(4) << "\n  root basis: x=("
              << view->bonePalette[0][0] << "," << view->bonePalette[0][1] << ","
              << view->bonePalette[0][2] << ") y=(" << view->bonePalette[0][4] << ","
              << view->bonePalette[0][5] << "," << view->bonePalette[0][6] << ") z=("
              << view->bonePalette[0][8] << "," << view->bonePalette[0][9] << ","
              << view->bonePalette[0][10] << ")" << std::defaultfloat << '\n';

    const auto root = orphen::ported::model::FUN_0020cdc0_entity_root(
        {view->position.x, view->position.y, view->position.z}, view->facingRadians,
        view->rotationX154, view->rotationY158, view->scale, view->scaleZ150);
    const auto unfiltered =
        orphen::ported::model::FUN_0020d618_build_palette(model, model.blob, entity.poseColumnAc, root);
    const auto atFirstColumn =
        orphen::ported::model::FUN_0020d618_build_palette(model, model.blob, firstColumn, root);

    const auto rowLength = [](const orphen::ported::model::Matrix4 &m, int row) {
      return std::sqrt(m[row * 4] * m[row * 4] + m[row * 4 + 1] * m[row * 4 + 1] +
                       m[row * 4 + 2] * m[row * 4 + 2]);
    };
    const auto originGap = [](const orphen::ported::model::Matrix4 &a,
                              const orphen::ported::model::Matrix4 &b) {
      const float dx = a[12] - b[12];
      const float dy = a[13] - b[13];
      const float dz = a[14] - b[14];
      return std::sqrt(dx * dx + dy * dy + dz * dz);
    };

    int firstFilterDivergence = -1;
    int firstColumnDivergence = -1;
    constexpr float kTolerance = 1e-3f;

    std::cout << "  bone  parent  live-origin                    scale    axes(x,y,z)          "
                 "keys(place/rot)   track\n";
    for (std::size_t bone = 0; bone < model.submeshes.size() && bone < view->bonePalette.size();
         ++bone)
    {
      const auto &live = view->bonePalette[bone];
      const auto &plain = unfiltered[bone];
      const auto &first = atFirstColumn[bone];
      const float filterGap = originGap(live, plain);
      const float columnGap = originGap(plain, first);
      if (firstFilterDivergence < 0 && filterGap > kTolerance)
      {
        firstFilterDivergence = static_cast<int>(bone);
      }
      if (firstColumnDivergence < 0 && columnGap > kTolerance)
      {
        firstColumnDivergence = static_cast<int>(bone);
      }
      // Three axis lengths, not one. FUN_0020cf28 composes a uniform scale, so
      // any spread between them is shear arriving from somewhere else -- which
      // a single "scale" column cannot show.
      const auto probe = orphen::ported::model::FUN_0020d378_probe_bone(
          model, model.blob, bone, entity.poseColumnAc);
      std::cout << "  " << std::setw(4) << bone << "  " << std::setw(6)
                << model.submeshes[bone].parentIndex << std::fixed << std::setprecision(3)
                << "  (" << std::setw(8) << live[12] << "," << std::setw(8) << live[13] << ","
                << std::setw(8) << live[14] << ")  " << std::setw(6) << rowLength(live, 0)
                << "  " << std::setw(6) << rowLength(live, 0) << "," << std::setw(6)
                << rowLength(live, 1) << "," << std::setw(6) << rowLength(live, 2)
                << std::defaultfloat << "   0x" << std::hex << probe.placementKey << "/0x"
                << probe.rotationKey << std::dec << (probe.sentinel ? " SENTINEL" : "")
                << (probe.trackInRange ? "" : " OFF-END") << "   0x" << std::hex
                << probe.trackOffset << std::dec << std::fixed << std::setprecision(3)
                << "  rot=(" << probe.rotationRadians.x << "," << probe.rotationRadians.y
                << "," << probe.rotationRadians.z << ")" << std::defaultfloat
                << '\n';
    }
    std::cout << std::defaultfloat;

    // What the passes ask the rasteriser for. A model that poses correctly but
    // looks wrong is being drawn wrong, and this is the next place to look:
    // FUN_00212058:137-141's mode nibble and alpha, per subdraw.
    {
      std::array<std::size_t, 4> modeCounts{};
      std::array<std::size_t, 4> modeAlphaSum{};
      for (const auto &subdraw : model.subdraws)
      {
        const std::size_t mode = subdraw.blendMode() & 3u;
        ++modeCounts[mode];
        modeAlphaSum[mode] += subdraw.alpha();
      }
      std::cout << "  subdraw blend modes (0 opaque / 1 alpha / 2 additive / 3 subtract):";
      for (std::size_t mode = 0; mode < 4; ++mode)
      {
        if (modeCounts[mode] == 0)
        {
          continue;
        }
        std::cout << "  " << mode << "=" << modeCounts[mode] << " (mean alpha "
                  << modeAlphaSum[mode] / modeCounts[mode] << ")";
      }
      std::cout << '\n';
    }

    std::cout << "  first bone where the filter diverges: "
              << (firstFilterDivergence < 0 ? std::string("none") : std::to_string(firstFilterDivergence))
              << "\n  first bone where the column diverges: "
              << (firstColumnDivergence < 0 ? std::string("none") : std::to_string(firstColumnDivergence))
              << '\n';
  }

  // The entity half: which model and texture each live entity resolved to, and
  // the resulting texture slot table.
  //
  // The slot table is the strongest check in the port, because it is a table
  // nobody here designed: FUN_00221d20 fills DAT_00315a98 in bundle order and
  // FUN_00210280 fills DAT_003429a8, and both are readable in the EE dump. If
  // the port's bank ranges, free-slot rule or static-bind handling are wrong,
  // the numbers move.
  void PortRuntime::printEntityModelBindings() const
  {
    EntityModelStore &store = const_cast<EntityModelStore &>(modelStore_);

    std::cout << "[models] entity bindings"
              << (store.bootBundleLoaded() ? "" : "  (no s00_e000 boot bundle)") << '\n';

    // The bbox beside it is rebuilt from a *fresh* palette. The renderer does
    // not use that one -- it uses `SceneObjectView::bonePalette`, which
    // PortRuntime::attachModel builds through FUN_0020d188's filter, and that
    // filter carries state across frames. When the two disagree, the model is
    // parsed fine and the pose is what is wrong, which is a completely
    // different bug from the one a garbled model implies.
    const auto livePaletteExtent = [&](std::size_t slot,
                                       const orphen::ported::model::Psc3Model &model) {
      std::ostringstream text;
      for (const auto &view : mapViewer_.sceneObjectViews())
      {
        if (view.slot != slot || view.bonePalette.empty())
        {
          continue;
        }
        orphen::ported::psm2::Bounds3 live;
        for (const auto &vertex : model.vertices)
        {
          const std::size_t bone =
              vertex.boneIndex < view.bonePalette.size() ? vertex.boneIndex : 0u;
          orphen::ported::psm2::includePoint(
              live, orphen::ported::model::transformPoint(vertex.position,
                                                          view.bonePalette[bone]));
        }
        const float span = std::max({live.max.x - live.min.x, live.max.y - live.min.y,
                                     live.max.z - live.min.z});
        text << std::fixed << std::setprecision(2) << "  live=" << span;
        // An order of magnitude past the fresh pose is not an animation, it is
        // a palette that has diverged.
        if (span > 8.0f)
        {
          text << " EXPLODED";
        }
        break;
      }
      return text.str();
    };

    const auto describe = [&](std::size_t slot, const orphen::ported::entity::OriginalEntity &entity) {
      const EntityModelBinding *binding = store.bindingForTypeId(entity.effectiveTypeId());
      std::cout << "  slot=" << std::setw(3) << slot
                << " type=0x" << std::hex << entity.typeId00 << std::dec;
      if (binding == nullptr)
      {
        std::cout << "  no model record (streamed or unresolved descriptor)\n";
        return;
      }
      std::cout << "  grp_" << std::hex << std::setw(4) << std::setfill('0') << binding->meshId
                << " tex_" << std::setw(4) << binding->textureId << std::dec << std::setfill(' ');
      if (binding->textureSlot == orphen::ported::resource::kNoTextureSlot)
      {
        std::cout << " slot=--";
      }
      else
      {
        std::cout << " slot=" << std::setw(2) << binding->textureSlot;
      }
      if (binding->model == nullptr)
      {
        std::cout << "  NO MODEL: " << binding->diagnostic;
      }
      else
      {
        // Posed extents, with the root left at identity. The raw parse bounds
        // are meaningless -- PSC3 vertex positions are bone-local -- so this is
        // the first number that can be sanity-checked, and the descriptor's
        // collision size is printed beside it to check against.
        const auto &model = *binding->model;
        const std::uint16_t column = orphen::ported::model::firstPoseColumnForAnimation(
            model, model.blob, entity.animationA0);
        // Same root matrix the renderer builds, so the printed bounds are in
        // world space and can be checked against the entity's own position.
        // This is what caught the models being drawn a basis change away from
        // where they belong.
        const auto root = orphen::ported::model::FUN_0020cdc0_entity_root(
            {entity.positionX20, entity.positionZ24, entity.positionY28}, entity.facingRadians5c,
            entity.rotationX154, entity.rotationY158, entity.scale14c, entity.scaleZ150);
        const auto palette =
            orphen::ported::model::FUN_0020d618_build_palette(model, model.blob, column, root);
        orphen::ported::psm2::Bounds3 posed;
        for (const auto &vertex : model.vertices)
        {
          const std::size_t bone = vertex.boneIndex < palette.size() ? vertex.boneIndex : 0u;
          orphen::ported::psm2::includePoint(
              posed, orphen::ported::model::transformPoint(vertex.position, palette[bone]));
        }
        std::cout << "  submeshes=" << model.submeshes.size()
                  << " verts=" << model.vertices.size()
                  << " anim=" << entity.animationA0 << " col=" << column
                  // +0x06 bit 0x10 is FUN_00225c90's early return: this entity's
                  // animation never advances. For map props it comes straight
                  // from the prop record's 0x4000 bit.
                  << ((entity.flags06 & 0x0010u) != 0 ? " HELD" : "")
                  << std::fixed << std::setprecision(2)
                  << "  posed=" << (posed.max.x - posed.min.x) << "x"
                  << (posed.max.y - posed.min.y) << "x" << (posed.max.z - posed.min.z)
                  << livePaletteExtent(slot, model)
                  << "  at=(" << (posed.min.x + posed.max.x) * 0.5f << ","
                  << (posed.min.y + posed.max.y) * 0.5f << "," << posed.min.z << ".."
                  << posed.max.z << ")"
                  << "  entity=(" << entity.positionX20 << "," << entity.positionZ24 << ","
                  << entity.positionY28 << ")"
                  << "  descriptor=" << entity.radius54 << "r/" << entity.height58 << "h"
                  << std::defaultfloat;

        // FUN_00212058:180-208, per *pass*, because the selector's meaning
        // depends on the owning primitive's flags. texFlags bits 10..7 are a
        // texture selector; primitive flag 0x800 decides how the original reads
        // it. With 0x800 clear the packet's byte 6 becomes the selector itself,
        // which on the map path (FUN_00211230:186) is `globalSlot + 1` -- so
        // selector N means global texture slot N-1, not the entity's bound one.
        // With 0x800 set, byte 6 goes to 0x3F (the bound slot) and the selector
        // rides in byte 5 instead. Selector 0 is the plain bound-slot case and
        // 0xF is the untextured/special mode.
        //
        // The port follows both forms: a `gslot` entry draws from that global
        // cache slot, a `bound+N` entry draws from the entity's own. What a
        // `bound+N` entry is worth reading for is the bound slot itself -- all
        // 336 of grp_00a8's passes are `bound+8/9/10`, so the ring is exactly
        // as textured as slot 37 is, and for a while slot 37 was empty.
        std::map<std::string, std::size_t> selectors;
        for (const auto &primitive : model.primitives)
        {
          if (primitive.skipped())
          {
            continue;
          }
          const bool boundSlotForm = (primitive.flags & 0x0800u) != 0;
          for (const std::int16_t index : primitive.subdrawIndices)
          {
            if (index < 0 || static_cast<std::size_t>(index) >= model.subdraws.size())
            {
              continue;
            }
            const std::uint16_t selector = model.subdraws[index].textureSlot();
            std::ostringstream key;
            if (selector == 0)
            {
              key << "bound";
            }
            else if (selector == 0xF)
            {
              key << "none";
            }
            else if (boundSlotForm)
            {
              key << "bound+" << selector;
            }
            else
            {
              key << "gslot" << (selector - 1);
            }
            ++selectors[key.str()];
          }
        }
        if (selectors.size() > 1 || (!selectors.empty() && selectors.begin()->first != "bound"))
        {
          std::cout << "  passes={";
          bool first = true;
          for (const auto &entry : selectors)
          {
            std::cout << (first ? "" : " ") << entry.first << ":" << entry.second;
            first = false;
          }
          std::cout << "}";
        }
      }
      std::cout << '\n';
    };

    describe(0, entityPool_.leadPlayer());
    // Every live slot, not just the script-spawned ones. A slot that is
    // allocated but not initialised still draws and still animates, and hiding
    // it here is how a cutscene stalled on an entity nobody could see.
    entityPool_.forEachActive(
        [&](std::size_t slot, const orphen::ported::entity::OriginalEntity &entity) {
          if (entityPool_.status(slot) == orphen::ported::entity::SlotStatus::Free)
          {
            return;
          }
          if (entityPool_.status(slot) != orphen::ported::entity::SlotStatus::ScriptSpawned)
          {
            std::cout << "  slot=" << std::setw(3) << slot << " (allocated, not script-spawned)";
          }
          describe(slot, entity);
        });

    std::cout << "[models] texture slots (DAT_00315a98 cache key / DAT_003429a8 resident)\n";
    for (std::size_t slot = 0; slot < orphen::ported::resource::kTextureSlotCount; ++slot)
    {
      const auto &state = store.textureSlots().slot(slot);
      if (!state.occupied() && state.DAT_00315a98_cacheKey == 0)
      {
        continue;
      }
      std::cout << "  slot " << std::setw(2) << slot
                << "  key=" << std::setw(6) << state.DAT_00315a98_cacheKey
                << "  resident=0x" << std::hex << std::setw(4) << std::setfill('0')
                << state.DAT_003429a8_residentId << std::dec << std::setfill(' ')
                << (state.texture.rgbaPixels.empty() ? "  (no pixels)" : "") << '\n';
    }
    std::cout << "[models] loaded=" << store.loadedModelCount()
              << " slotsOccupied=" << store.textureSlots().occupiedSlots()
              << " texturesMissing=" << store.textureSlots().missingTextures() << '\n';
  }

  // Dumps every primitive whose bounds come within `radius` of a world point,
  // with the fields that decide how it draws. This is a hypothesis-testing
  // tool for questions like "why did that thing vanish", not part of the port.
  void PortRuntime::printPrimitiveProbe(const orphen::ported::psm2::Vec3 &centre, float radius) const
  {
    const auto *map = mapViewer_.loadedMap();
    if (map == nullptr)
    {
      std::cout << "[probe] no map loaded\n";
      return;
    }

    std::cout << "[probe] primitives within " << radius << " of ("
              << centre.x << ", " << centre.y << ", " << centre.z << ")\n";

    for (std::size_t index = 0; index < map->DAT_003556ac_dRecords80.size(); ++index)
    {
      const auto &record80 = map->DAT_003556ac_dRecords80[index];
      const auto &record78 = map->DAT_003556b0_dRecords78[index];
      if (orphen::ported::psm2::distance(record80.center, centre) > radius + record80.radius)
      {
        continue;
      }

      std::cout << "  #" << index
                << " flags=0x" << std::hex << record80.primitiveFlags
                // record78 +0x00. FUN_00227840:126-131 gates its ground scan on
                // bits 0x800 and 0x100 of this, not on terrainFlags, so a probe
                // that omits it cannot explain why a surface was or was not
                // stood on.
                << " lead=0x" << record78.leadingWord
                << " terrain=0x" << record78.terrainFlags << std::dec
                << " centre=(" << formatNumber(record80.center.x) << "," << formatNumber(record80.center.y)
                << "," << formatNumber(record80.center.z) << ")"
                << " r=" << formatNumber(record80.radius)
                << " n=(" << formatNumber(record78.unitNormal[0].x) << ","
                << formatNumber(record78.unitNormal[0].y) << ","
                << formatNumber(record78.unitNormal[0].z) << ")"
                << " corners=" << ((record80.primitiveFlags & 0x4000) != 0 ? 3 : 4)
                << " alpha=0x" << std::hex << static_cast<int>(record80.staticAlpha) << std::dec;

      for (std::size_t slot = 0; slot < record80.materialSlots.size(); ++slot)
      {
        const auto &material = record80.materialSlots[slot];
        if (!material.present())
        {
          continue;
        }
        std::cout << " | slot" << slot << " type=0x" << std::hex << static_cast<int>(material.type)
                  << " a=0x" << static_cast<int>(material.alpha)
                  << " f=0x" << static_cast<int>(material.flags) << std::dec;
        // The four corner (u, v) byte pairs. Which band of a 256x256 page a
        // primitive samples is the only way to tell a lantern glow from a rain
        // sheet when both are additive draws off the same effects page.
        if (material.textured())
        {
          std::cout << " uv=";
          for (std::size_t corner = 0; corner < 4; ++corner)
          {
            std::cout << (corner != 0 ? "," : "")
                      << static_cast<int>(material.textureCoordinates[corner * 2]) << ":"
                      << static_cast<int>(material.textureCoordinates[corner * 2 + 1]);
          }
        }
      }

      // The four corners in world space. The centre/radius pair above is enough
      // to find a primitive but not to say whether a footprint corner lands on
      // it, which is the question a ground-scan argument always comes down to.
      std::cout << " v=";
      const std::size_t cornerCount = (record80.primitiveFlags & 0x4000) != 0 ? 3u : 4u;
      for (std::size_t corner = 0; corner < cornerCount; ++corner)
      {
        const std::size_t vertex = record78.vertexIndices[corner];
        if (vertex >= map->DAT_0035569c_sectionCRecords.size())
        {
          break;
        }
        const auto &vertexPosition = map->DAT_0035569c_sectionCRecords[vertex].position;
        std::cout << "(" << formatNumber(vertexPosition.x) << ","
                  << formatNumber(vertexPosition.y) << ","
                  << formatNumber(vertexPosition.z) << ")";
      }
      std::cout << '\n';
    }
  }

  // What the ported render pipeline did on the last frame, plus the one thing
  // that cannot be checked by looking at a picture: whether the winding the
  // plane normals imply agrees with the map's own ceiling flag. FUN_00227840
  // marks downward-facing primitives with 0x100 on 0x78 +0x00, so their unit
  // normal should point down. A large disagreement count means backface
  // culling is inverted, not that the map is broken.
  void PortRuntime::printRenderReport() const
  {
    const auto *map = mapViewer_.loadedMap();
    if (map == nullptr)
    {
      std::cout << "[render] no map loaded\n";
      return;
    }

    // The camera state, in the same terms the EE dump stores it, so the two can
    // be read side by side. s01_e24.bin at spawn holds:
    //   DAT_0058c0a8 eye    (-6.1011, -12.7500, 0.8751)
    //   DAT_0058be90 lookAt (-3.2500, -12.7500, 0.8000)
    //   fGpffffb6d4 yaw 0.000000   fGpffffb6d8 pitch -0.165120
    //   fGpffffad28 distance 3.000000    slot 0 at (-3.2500, -12.7500, 0.0000)
    {
      const auto &pose = fieldCamera_.pose();
      const auto &lead = entityPool_.leadPlayer();
      std::cout << "[camera] eye=(" << pose.eye.x << ", " << pose.eye.y << ", " << pose.eye.z
                << ") lookAt=(" << pose.target.x << ", " << pose.target.y << ", " << pose.target.z
                << ")\n";
      std::cout << "[camera] yaw=" << fieldCamera_.yawRadians()
                << " pitch=" << fieldCamera_.pitchRadians()
                << " distance=" << fieldCamera_.followDistance() << '\n';
      std::cout << "[camera] lookAt.z - player.z = " << (pose.target.z - lead.positionY28)
                << "   eye.z - player.z = " << (pose.eye.z - lead.positionY28) << '\n';
      // What the view matrix actually aims at: FUN_0020bec8 lifts the eye by
      // fGpffff808c before pitching, so this is the height the screen centre
      // lands on at the player's horizontal distance. The dump's is 0.8000.
      const float dx = pose.target.x - pose.eye.x;
      const float dy = pose.target.y - pose.eye.y;
      const float horizontal = std::sqrt(dx * dx + dy * dy);
      const float viewEyeZ = pose.eye.z + orphen::ported::render::constants::kEyeHeightOffset;
      std::cout << "[camera] screen centre lands at z = "
                << (viewEyeZ + horizontal * std::tan(fieldCamera_.pitchRadians()))
                << " (player z " << lead.positionY28 << ", dump 0.8000)\n";
    }

    constexpr std::uint32_t kCeilingBit = 0x100;
    constexpr std::uint32_t kTwoSidedBit = 0x1;
    // A wall's normal is horizontal, so "not pointing up" is only a winding
    // error when it points *down*. Splitting the three cases is what makes
    // this number readable.
    constexpr float kFlatThreshold = 0.001f;
    std::size_t ceilingCount = 0;
    std::size_t ceilingPointingDown = 0;
    std::size_t otherUp = 0;
    std::size_t otherDown = 0;
    std::size_t otherFlat = 0;
    std::size_t fadingNow = 0;
    std::size_t twoSided = 0;

    for (std::size_t index = 0; index < map->DAT_003556b0_dRecords78.size(); ++index)
    {
      const auto &record78 = map->DAT_003556b0_dRecords78[index];
      const float normalZ = record78.unitNormal[0].z;
      if ((record78.leadingWord & kCeilingBit) != 0)
      {
        ++ceilingCount;
        if (normalZ < 0.0f)
        {
          ++ceilingPointingDown;
        }
      }
      else if (normalZ > kFlatThreshold)
      {
        ++otherUp;
      }
      else if (normalZ < -kFlatThreshold)
      {
        ++otherDown;
      }
      else
      {
        ++otherFlat;
      }

      if (map->DAT_003556ac_dRecords80[index].dynamicFade < orphen::ported::psm2::kFadeCeiling)
      {
        ++fadingNow;
      }
      if ((map->DAT_003556ac_dRecords80[index].primitiveFlags & kTwoSidedBit) != 0)
      {
        ++twoSided;
      }
    }

    // The scene environment block, so it can be diffed against an EE dump
    // directly: s01_e24.bin has 0x35566c=0x708090, 0x355670=0x2050a0,
    // 0x355674=0x505050, 0x35567c=8, 0x355680=32, 0x355628=32.
    const auto &environment = sceneScript_.state();

    // VU1 0x01d1 floors every light intensity at `~record[+0x2D] / 320`, and
    // 0x01ba skips lighting outright on flag bit 13. Both are per primitive, so
    // the useful thing to print is the spread rather than a single value.
    const auto lightFloorSummary = [this]() {
      const auto *map = mapViewer_.loadedMap();
      if (map == nullptr || map->DAT_003556ac_dRecords80.empty())
      {
        return std::string("light floor: no map loaded");
      }
      float lowest = 1.0f;
      float highest = 0.0f;
      double total = 0.0;
      std::size_t unlit = 0;
      for (const auto &record : map->DAT_003556ac_dRecords80)
      {
        const float floorValue =
            orphen::ported::render::SceneLighting::floorFromSourceByte(record.staticAlpha);
        lowest = std::min(lowest, floorValue);
        highest = std::max(highest, floorValue);
        total += floorValue;
        if ((record.primitiveFlags & 0x2000u) != 0)
        {
          ++unlit;
        }
      }
      std::ostringstream out;
      out << "light floor: " << lowest << ".." << highest << " mean "
          << total / static_cast<double>(map->DAT_003556ac_dRecords80.size())
          << " over " << map->DAT_003556ac_dRecords80.size() << " primitives; "
          << unlit << " unlit";
      return out.str();
    };

    std::cout << "[render] draw distance " << mapViewer_.drawDistance()
              << " fog band " << mapViewer_.fogNear() << ".." << mapViewer_.fogFar()
              << " fog colour 0x" << std::hex << mapViewer_.fogColour() << std::dec << '\n'
              << "[render] light1 0x" << std::hex << environment.uGpffffb6fc_globalRgb
              << " light2 0x" << environment.uGpffffb700_vectorRgb << std::dec
              << " dir1 " << environment.DAT_003439c8_vector[0]
              << ',' << environment.DAT_003439c8_vector[1]
              << ',' << environment.DAT_003439c8_vector[2]
              << "  (ambient 0x2a7 / light0 0x2a3 / dir 0x2a0..2, VU1 0x1b2)\n"
              << "[render] " << lightFloorSummary() << '\n'
              << "[render] gleam half-vector "
              << mapViewer_.sceneLighting().gleamDirection.x << ','
              << mapViewer_.sceneLighting().gleamDirection.y << ','
              << mapViewer_.sceneLighting().gleamDirection.z
              << "  (VU1 mem[0x18], DAT_00314800)\n"
              << "[render] lighting toggles: floor="
              << (mapViewer_.sceneLighting().applyLightFloor ? "on" : "off")
              << " entity-floor="
              << (mapViewer_.sceneLighting().applyEntityLightFloor ? "on" : "off")
              << " unlit=" << (mapViewer_.sceneLighting().applyUnlitFlag ? "on" : "off")
              << " points=" << (suppressPointLights_ ? "off" : "on") << "/"
              << mapViewer_.sceneLighting().pointLightCount
              << '\n'
              << "[render] primitives=" << visibilityReport_.primitiveCount
              << " drawn=" << visibilityReport_.drawn
              << " hidden=" << visibilityReport_.hiddenSkipped
              << " behind-near-plane=" << visibilityReport_.nearRejected
              << " outside-sides=" << visibilityReport_.sideRejected
              << " beyond-draw-distance=" << visibilityReport_.drawDistanceRejected
              << " near-clipped=" << visibilityReport_.nearClipped << '\n'
              << "[render] of the drawn set, " << visibilityReport_.drawnFrontFacing
              << " face the camera and " << visibilityReport_.drawnBackFacing
              << " face away (culled unless two-sided)\n"
              << "[render] fade: " << visibilityReport_.faded << " fading of "
              << visibilityReport_.fadeCandidates << " candidates; blocked by blend "
              << visibilityReport_.fadeBlockedByBlend << ", height "
              << visibilityReport_.fadeBlockedByHeight << ", band "
              << visibilityReport_.fadeBlockedByBand << ", overlap "
              << visibilityReport_.fadeBlockedByOverlap << '\n'
              << "[render] " << fadingNow << " primitives hold a fade below the ceiling value\n"
              << "[render] winding oracle: " << ceilingPointingDown << '/' << ceilingCount
              << " 0x100 primitives point down; others: " << otherUp << " up, "
              << otherDown << " down, " << otherFlat << " vertical\n"
              << "[render] " << twoSided << " primitives are two-sided (flag 0x1) and skip culling\n";

    if (printGleamReport_)
    {
      std::cout << "[gleam] " << gleamProbes_.size()
                << " models reached the specular pass on the final rendered frame"
                << (gleamProbes_.empty()
                        ? "  <- nothing measured. The probe only fills from render(),"
                          " so run windowed with the model on screen and close the"
                          " window to print this."
                        : "")
                << '\n';
      for (const auto &probe : gleamProbes_)
      {
        std::cout << "[gleam]  slot=" << probe.slot << " type=0x" << std::hex
                  << probe.typeId << std::dec << "  prims=" << probe.primitivesTested
                  << " corners=" << probe.cornersEvaluated << " lit=" << probe.cornersLit
                  << "  maxDot=" << probe.maxDot << " maxAlpha=" << probe.maxOpacity
                  << "  |N|=" << probe.minNormalLength << ".." << probe.maxNormalLength
                  << '\n';
      }
      // A model absent from that list never reached the pass at all, which is a
      // different failure from reaching it and never clearing the threshold.
      // |N| away from 1.0 means posedWorldNormal is scaling, which inflates the
      // dot product and would over-brighten every highlight it feeds.
    }

    // The near-plane polygon clip itself is not ported: the original hands
    // those primitives to FUN_00209ca0 -> FUN_0020b600, while the port draws
    // them whole and lets GL clip. The fade path for them *is* ported, and it
    // is the looser of the two condition sets.
    if (visibilityReport_.nearClipped > 0)
    {
      std::cout << "[render] " << visibilityReport_.nearClipped
                << " primitives straddle the near plane; GL clips them rather than FUN_0020b600\n";
    }
  }

  // Resolves every live entity's behavior straight from the pool rather than
  // from the trace, so the report is meaningful under --load-only, before a
  // single frame has run. Trace counts are appended when frames have run.
  void PortRuntime::printActorReport() const
  {
    std::cout << "\n=== actor report ===\n";
    if (!actorDispatchTable_.available())
    {
      std::cout << "no executable loaded; the actor behavior tables could not be read.\n"
                   "Pass --elf <SLUS_200.11> or put it in the disc root.\n";
    }

    // Slot 0 is not in the loop below -- FUN_00239ce0 starts at slot 2 -- but
    // where the player is standing decides every floor-panel test, so the report
    // is not usable for that question without it.
    {
      const auto &lead = entityPool_.leadPlayer();
      std::cout << "  slot=0 LEAD pos=(" << std::fixed << std::setprecision(2)
                << lead.positionX20 << "," << lead.positionZ24 << "," << lead.positionY28 << ")"
                << " facing=" << std::setprecision(3) << lead.facingRadians5c << std::defaultfloat
                << " state=" << lead.state60
                // +0x04, the debug overlay's AF. Bit 0x100 turns FUN_002262c0
                // off entirely, so it decides whether anything below is physics
                // output or a scripted pose.
                << " af=0x" << std::hex << std::setw(4) << std::setfill('0') << lead.halfword04
                << std::setfill(' ') << std::dec
                << " terrainWord=0x" << std::hex << lead.flagWord6c << std::dec
                << " (panel bits 0x" << std::hex << (lead.flagWord6c & 0xF0u) << std::dec << ")\n";
    }

    std::size_t live = 0;
    entityPool_.forEachActive(
        [&](std::size_t slot, const orphen::ported::entity::OriginalEntity &entity)
        {
          if (entityPool_.status(slot) != orphen::ported::entity::SlotStatus::ScriptSpawned)
          {
            return;
          }
          ++live;
          const auto handler = actorDispatchTable_.FUN_00239ce0_resolve(entity.typeId00);
          const bool implemented =
              handler.address != 0 &&
              orphen::ported::entity::actorHandlerIsImplemented(handler.address);
          const char *name = orphen::ported::entity::actorHandlerName(handler.address);

          std::cout << "  slot=" << slot
                    << " type=0x" << std::hex << entity.typeId00 << std::dec;
          // Type 0x38 is a role opcode 0x66 stamps over the real type, which it
          // parks at +0x1CE. Printing the raw id alone makes fourteen different
          // characters look like fourteen copies of one thing, and hides which
          // script body each is running.
          if (entity.typeId00 == 0x38)
          {
            std::cout << "(was 0x" << std::hex << entity.originalType1ce
                      << " body 0x" << entity.recordId130 << std::dec << ")";
          }
          std::cout
                    << " state=" << entity.state60
                    << " anim=" << entity.animationA0
                    // +0x04, so a report can be diffed straight against an EE
                    // dump's entity block. Bit 3 in particular decides whether a
                    // waypoint path is allowed to move an actor vertically.
                    << " af=0x" << std::hex << std::setw(4) << std::setfill('0')
                    << entity.halfword04 << std::dec << std::setfill(' ')
                    << " pos=(" << std::fixed << std::setprecision(2)
                    << entity.positionX20 << "," << entity.positionZ24 << "," << entity.positionY28 << ")"
                    << " floor=" << entity.groundHeight4c;
          // What the map says is under the entity right now, asked the way
          // FUN_00227070 asks it -- within the entity's own feet-to-head band.
          // Without the band a stacked map answers with the wrong storey, which
          // is how s01_e012's cast ended up on the upper deck.
          if (const auto *map = mapViewer_.loadedMap(); map != nullptr)
          {
            const Psm2TerrainQueryOptions options{
                0, false, Psm2ActorBody{entity.positionY28, entity.positionY28 + entity.height58}};
            const auto hit = queryPsm2GroundAt(*map, entity.positionX20, entity.positionZ24,
                                               entity.positionY28, options);
            std::cout << " terrain=";
            if (hit.has_value())
            {
              std::cout << hit->height;
            }
            else
            {
              std::cout << "none";
            }
          }
          std::cout << " facing=" << std::setprecision(3) << entity.facingRadians5c
                    << std::defaultfloat;
          // FUN_0020c5a8's first-pass skip. Worth printing: an entity that
          // ticks but is never submitted looks identical to a missing one in
          // every other column.
          if ((entity.descriptorFlags02 & 0x0200u) != 0)
          {
            std::cout << " NODRAW";
          }
          std::cout << " " << actorHandlerSourceName(handler.source);
          if (handler.address != 0)
          {
            std::cout << " -> 0x" << std::hex << handler.address << std::dec;
            if (name != nullptr)
            {
              std::cout << ' ' << name;
            }
            std::cout << (implemented ? "  implemented" : "  UNIMPLEMENTED");
          }
          else
          {
            std::cout << "  UNRESOLVED";
          }
          std::cout << '\n';

          // The bandana's entity position is a bone-local offset, so the line
          // above says nothing about where it actually is. Its rope is the
          // interesting state, and `s01_e24.bin` has the same numbers to check
          // against: the anchor at (-3.31224, -12.75, 0.93703) with the player
          // standing at (-3.25, -12.75, 0) and each link exactly 0.025 long.
          if (entity.typeId00 == orphen::ported::entity::kBandanaTypeId)
          {
            for (std::size_t chainIndex = 0;
                 chainIndex < orphen::ported::entity::kBandanaChainCount; ++chainIndex)
            {
              const auto &chain = DAT_0054ee00_bandana_.chains[chainIndex];
              const auto &anchor = chain.segments.front().position;
              const auto &tip = chain.segments.back().position;
              const float dx = tip.x - anchor.x;
              const float dy = tip.y - anchor.y;
              const float dz = tip.z - anchor.z;
              // The tip's bone override translation, which is what the dump
              // pins directly: (spread, DAT_003151a0[9], -0.225) at rest, i.e.
              // (-0.011, 0.067, -0.225) for chain 0 and (+0.011, ...) for chain
              // 1. It is the number the sin/cos identity gets wrong -- swap them
              // and the clamp lands in the first slot instead of the second.
              const std::size_t tipBone = chainIndex * 9u + 1u;
              const auto &pose = DAT_004a7e00_boneOverrides_[slot].overrides[tipBone].fields;
              std::cout << "    chain " << chainIndex << " gravity=" << std::fixed
                        << std::setprecision(3) << chain.gravity << " anchor=("
                        << std::setprecision(5) << anchor.x << "," << anchor.y << ","
                        << anchor.z << ") tip=(" << tip.x << "," << tip.y << "," << tip.z
                        << ") span=" << std::sqrt(dx * dx + dy * dy + dz * dz)
                        << " tipBone" << tipBone << ".t=(" << pose[0] << "," << pose[1]
                        << "," << pose[2] << ")" << std::defaultfloat << '\n';
            }
          }
        });

    std::cout << "live actors: " << live << " (slots 0 and 1 are not ticked by FUN_00239ce0)\n";

    if (!actorTrace_.types().empty())
    {
      std::cout << "dispatched over " << frameCount_ << " frames:\n";
      for (const auto &entry : actorTrace_.types())
      {
        std::cout << "  type=0x" << std::hex << entry.first << std::dec
                  << " entities=" << entry.second.entityCount
                  << " ticks=" << entry.second.tickCount
                  << " firstSlot=" << entry.second.firstSlot
                  << (entry.second.implemented ? "  implemented" : "  UNIMPLEMENTED") << '\n';
      }
      if (!actorTrace_.states().empty())
      {
        std::cout << "state handlers reached (the second dispatch, on entity +0x60):\n";
        for (const auto &entry : actorTrace_.states())
        {
          std::cout << "  type=0x" << std::hex << entry.first.first << std::dec
                    << " state=" << entry.first.second
                    << " -> 0x" << std::hex << entry.second.handlerAddress << std::dec
                    << " ticks=" << entry.second.tickCount
                    << (entry.second.implemented ? "  implemented" : "  UNIMPLEMENTED") << '\n';
        }
        std::cout << "unimplemented state handlers: " << actorTrace_.unimplementedStateCount() << '\n';
      }

      if (actorTrace_.enemyAttackHitCount() != 0)
      {
        std::cout << "enemy attacks that fired: "
                  << actorTrace_.enemyAttackHitCount()
                  << " (FUN_002ebde0 / FUN_002ebad8 / FUN_002ec920 / FUN_002ecc68)\n";
      }

      std::cout << "skipped: hidden=" << actorTrace_.hiddenCount()
                << " suspended=" << actorTrace_.suspendedCount()
                << " fading=" << actorTrace_.fadingCount() << '\n';
      std::cout << "unimplemented behaviors: " << actorTrace_.unimplementedTypeCount()
                << " distinct types, " << actorTrace_.unimplementedEntityCount() << " entities\n";
      if (const std::uint32_t held = orphen::ported::entity::FUN_0029c468_unported_move_frames();
          held != 0)
      {
        std::cout << "mast boss (0x95): " << held << " frames in state "
                  << orphen::ported::entity::FUN_0029c468_unported_move_state()
                  << ", which DAT_00325E28 picked and this port has no handler for\n";
      }
    }
    {
      const auto &collision = orphen::ported::entity::entityCollisionStats();
      std::cout << "entity collision: sweeps=" << collision.sweeps
                << " clamps=" << collision.clamps << " shoves=" << collision.shoves << '\n';
    }
    {
      const auto &hits = orphen::ported::entity::hitTestStats();
      std::cout << "hit tests: sweeps=" << hits.tests << " boxes=" << hits.boxes
                << " contacts=" << hits.contacts << " damage=" << hits.damage << "\n";
      if (hits.lastSweepValid)
      {
        std::cout << "  last sweep box: x [" << hits.lastSweepBounds[0] << ", "
                  << hits.lastSweepBounds[1] << "] y [" << hits.lastSweepBounds[2] << ", "
                  << hits.lastSweepBounds[3] << "] z [" << hits.lastSweepBounds[4] << ", "
                  << hits.lastSweepBounds[5] << "]\n";
      }
    }
    // DAT_00355620. Zero alive with a behaviour installed means every particle
    // a burst seeded has since faded out, which is the normal resting state.
    std::cout << "dust puffs: alive=" << DAT_00355a9c_dust_.aliveCount() << "\n";
    std::cout << "smoke cloud: particles=" << DAT_0054f080_smoke_.DAT_00354c5c_count()
              << " visible=" << DAT_0054f080_smoke_.visibleCount()
              << " rgb=0x" << std::hex << DAT_0054f080_smoke_.DAT_00355a44_rgb()
              << " alphaCeiling=0x" << DAT_0054f080_smoke_.DAT_00355a40_alphaCeiling() << std::dec
              << " scale=" << DAT_0054f080_smoke_.DAT_00355a48_scale()
              << (DAT_0054f080_smoke_.DAT_00354c5c_count() > 0
                      ? "  (slot 0x2A bank 0, PSMT4, src-alpha)"
                      : "")
              << '\n';
    std::cout << "spray particles: alive=" << DAT_00355b58_spray_.DAT_00355b54_aliveCount()
              << " gate=" << (DAT_00355b58_spray_.DAT_00354cbc_gate() ? 1 : 0)
              << " drawn=" << DAT_00355b58_spray_.drawList().size() << "\n";
    std::cout << "rain: alive=" << DAT_00355ac0_rain_.iGpffffbb30_aliveCount()
              << " gate=" << (DAT_00355ac0_rain_.uGpffffad38_gate() ? 1 : 0)
              << " entity=" << DAT_00355ac0_rain_.uGpffffbb4c_entityIndex()
              << " drawn=" << DAT_00355ac0_rain_.drawList().size() << " splashes="
              << std::count_if(DAT_00355ac0_rain_.drawList().begin(),
                               DAT_00355ac0_rain_.drawList().end(),
                               [](const orphen::ported::entity::RainQuad &drop)
                               { return drop.splash; })
              << "\n";
    std::cout << "snow: alive=" << DAT_00355ae0_snow_.DAT_00355ac4_aliveCount()
              << " gate=" << (DAT_00355ae0_snow_.DAT_00354cac_gate() ? 1 : 0)
              << " entity=" << DAT_00355ae0_snow_.DAT_00355adc_entityIndex()
              << " drawn=" << DAT_00355ae0_snow_.drawList().size() << "\n";
    std::cout << "haze field: alive=" << DAT_00355b50_haze_.iGpffffbbc4_aliveCount()
              << " gate=" << (DAT_00355b50_haze_.DAT_00354cb8_gate() ? 1 : 0)
              << " entity=" << DAT_00355b50_haze_.DAT_00355b4c_entityIndex()
              << " drawn=" << DAT_00355b50_haze_.drawList().size() << '\n';
    std::cout << "fountain particles: alive=" << DAT_00355b60_fountain_.DAT_00355b5c_aliveCount()
              << " gate=" << (DAT_00355b60_fountain_.DAT_00354cc0_gate() ? 1 : 0)
              << " drawn=" << DAT_00355b60_fountain_.drawList().size() << "\n";
    std::cout << "plumes: emitters=" << DAT_00355b6c_plumes_.iGpffffbbf8_emitterCount()
              << " puffs=" << DAT_00355b6c_plumes_.iGpffffbbf4_puffCount()
              << " gate=" << (DAT_00355b6c_plumes_.DAT_00354cc4_gate() ? 1 : 0)
              << " drawn=" << DAT_00355b6c_plumes_.drawList().size() << "\n";
    for (const auto &emitter : DAT_00355b6c_plumes_.emitters())
    {
      if (!emitter.alive())
      {
        continue;
      }
      std::cout << "  emitter at (" << emitter.x00 << ", " << emitter.y04 << ", " << emitter.z08
                << ") size=" << emitter.size30 << " rise=" << emitter.riseSpeed18
                << " burst=" << emitter.burstCount26 << " life=" << emitter.total2c
                << " cycles=" << static_cast<int>(emitter.cycles38)
                << " flame=" << static_cast<int>(emitter.flameFlag24) << "\n";
    }
    std::cout << "gather streaks: groups=" << DAT_00355b80_gather_.DAT_00355b88_activeGroups()
              << " gate=" << (DAT_00355b80_gather_.DAT_00354cc8_gate() ? 1 : 0)
              << " drawn=" << DAT_00355b80_gather_.drawList().size() << "\n";
    std::cout << "particles: alive=" << DAT_00355620_particles_.aliveCount()
              << " behaviour="
              << (DAT_00355620_particles_.DAT_00355e0c_behaviour() ==
                          orphen::ported::entity::ParticleBehaviour::FUN_002d2348_sparks
                      ? "FUN_002d2348"
              : DAT_00355620_particles_.DAT_00355e0c_behaviour() ==
                          orphen::ported::entity::ParticleBehaviour::FUN_002d3320_gameOverDust
                      ? "FUN_002d3320"
                      : "none")
              << "\n";

    // DAT_00355B74. `groups` is cGpffffbc0c, so it is also how many hits are
    // currently showing -- ten is the ceiling and an eleventh shows nothing.
    std::cout << "hit sparks: alive=" << DAT_00355b74_hitSparks_.aliveCount()
              << " groups=" << static_cast<int>(DAT_00355b74_hitSparks_.DAT_00355b7c_activeGroups())
              << "\n";
    std::cout << "motion trails: slots=" << DAT_004fbc7c_weaponTrails_.liveSlotCount()
              << " mask=0x" << std::hex << DAT_004fbc7c_weaponTrails_.DAT_00355a3c_mask()
              << std::dec << "\n";

    std::cout << "=== end actor report ===\n\n";
  }

  // The outcome half of the confirm button. FUN_00252828 decides *what* an
  // interaction is; this applies it, because the two outcomes live in systems
  // the player controller has no business reaching -- one is an event flag, the
  // other is a scene script entry.
  bool PortRuntime::runInteractionProbe()
  {
    const auto result = orphen::ported::player::FUN_00252cc0_probe_for_interaction(
        entityPool_,
        0,
        [this](std::uint32_t flagId) { return sceneScript_.state().FUN_00266368_eventFlag(flagId); },
        sceneScript_.state().DAT_00343688_partyRecords[0].byte09);

    switch (result.kind)
    {
    case orphen::ported::player::InteractionKind::Chest:
    {
      // FUN_00252828's chest branch: state 0xC with animation 1. Everything
      // after that is the cutscene, which runs out of the player state table
      // -- see ported/player/original_chest_cutscene.*. It is what sets the
      // event flag, on the frame animation 0x57 reaches its marked keyframe.
      //
      // FUN_00252828 has already written the chest's slot to the player's
      // +0x198 and 0x4B00 to +0x1B8; the probe reproduces both.
      auto &lead = entityPool_.leadPlayer();
      lead.state60 = 0x0C;
      lead.stateResetA4 = 999;
      lead.animationA0 = 1;
      lead.previousSubstateA2 = 0xffff;
      lead.flags06 &= 0xff38;
      lead.timelineCursorA8 = 0;
      std::cout << "[interact] chest slot=" << result.targetSlot
                << " flag=0x" << std::hex << result.chestFlagId << std::dec
                << " -> player state 0xC (chest cutscene)\n";
      return true;
    }

    case orphen::ported::player::InteractionKind::ScriptedEntity:
    {
      // Party members (types 0x03..0x07) come here. The original points
      // psGpffffb79c at the entity and runs the scene script's header word 3;
      // the port selects the same entity and runs the same entry, and if that
      // entry reaches an opcode with no implementation the existing report
      // names it rather than pretending the interaction worked.
      //
      // The actual party swap -- rebinding pool slot 0, the camera and the
      // controller to another entity -- is not implemented.
      //
      // **FUN_0025b978 is three statements, and the port only had two:**
      //
      //   psGpffffb0d4 = psGpffffb79c;                    // select the target
      //   if (*psGpffffb79c == 0x38) target[+0x1CC] = 1;  // the interact pulse
      //   FUN_0025bc68(header word 3);
      //
      // The pulse is the whole mechanism for anything the *script* owns. A
      // type-0x38 entity's behaviour, FUN_0025bf20, re-enters its body from the
      // top every frame with itself as both selection and focus, and the body
      // tests +0x1CC through 0xE9 -- read and clear. With nothing ever setting
      // it, that test read zero forever and every scripted object in the scene
      // was inert to the player.
      //
      // s01_e012's doors are exactly this. Seven type 0x293 entities, five live
      // after the opening, each converted by 0x66 to type 0x38 with its own
      // 0x78-byte body in 0x39d9..0x3d40. Each body reads:
      //
      //   if (work[14] == -1)            // no other door mid-animation
      //     if (0xE9) 0xEC(1);           // interacted with -> step 1
      //     switch (0xED) {
      //       case 1: work[14] = <door id>; 0x90 <audio>;
      //               0x9D(0xA0, 0xb348);   // queue the body at 0xb348
      //               0xEC(2);
      //       case 2: 0xF5 ...
      //     }
      //
      // and 0xb348 is subproc **4739**, the shared door driver keyed on
      // work[14] -- which is why the debug overlay names the same subproc id
      // whichever of the five doors is opened.
      //
      // FUN_0025b978 sets the selection but *not* the focus (iGpffffb0d8); the
      // focus is installed by FUN_0025bf20 when the entity's own body runs.
      // FUN_00239ce0 comes after FUN_00251ed8 in FUN_002239c8, so the pulse is
      // raised and consumed on the same frame.
      auto &scriptedTarget = entityPool_.slot(result.targetSlot);
      if (scriptedTarget.typeId00 == 0x38)
      {
        scriptedTarget.interactPulse1cc = 1;
      }
      std::cout << "[interact] scripted entity slot=" << result.targetSlot
                << " type=0x" << std::hex << result.targetType << std::dec
                << (scriptedTarget.typeId00 == 0x38 ? " pulse +0x1CC=1" : "")
                << " -> scene script header word 3\n";
      sceneScript_.runEntryForEntity(orphen::ported::script::SceneScriptEntry::ActorStatePrimary,
                                     scriptEnvironment(),
                                     scriptTrace_,
                                     result.targetSlot);
      reportTickHalt("interaction (header word 3)");
      return true;
    }

    case orphen::ported::player::InteractionKind::PushProp:
    {
      // FUN_00225BF0(player, 8, 0x2C): original_player_push.cpp has it from here.
      auto &lead = entityPool_.leadPlayer();
      lead.state60 = 8;
      lead.stateResetA4 = 999;
      lead.animationA0 = 0x2C;
      lead.previousSubstateA2 = 0xffff;
      lead.flags06 &= 0xff38;
      lead.timelineCursorA8 = 0;
      std::cout << "[interact] push prop slot=" << result.targetSlot
                << " type=0x" << std::hex << result.targetType << std::dec << " weight="
                << static_cast<int>(entityPool_.slot(result.targetSlot).objectByte132) << '\n';
      return true;
    }

    case orphen::ported::player::InteractionKind::LiftProp:
      std::cout << "[interact] prop slot=" << result.targetSlot
                << " type=0x" << std::hex << result.targetType << std::dec
                << " can be picked up (state 9, not ported)\n";
      return true;

    case orphen::ported::player::InteractionKind::None:
    default:
      return false;
    }
  }

  // The panels are the one thing in this scene that fires from where you stand
  // rather than from a button, so a windowed session has no way to tell whether
  // one triggered. Reported on the rising edge: once when you step on, again
  // only if you step off and back on.
  void PortRuntime::reportPanelActivity()
  {
    for (const auto &entry : scriptTrace_.terrainTriggers())
    {
      const bool passing = entry.second.passes != 0 && entry.second.observedWord != 0 &&
                           (entry.second.observedWord & entry.second.mask) != 0;
      bool &wasPassing = triggerWasPassing_[entry.first];
      if (passing && !wasPassing)
      {
        std::cout << "[trigger] terrain flag 0x" << std::hex << entry.second.mask
                  << " matched (script @0x" << entry.first << std::dec << ")\n";
      }
      wasPassing = passing;
    }

    if (scriptTrace_.fadesArmed().size() > reportedFadeArms_)
    {
      reportedFadeArms_ = static_cast<std::uint32_t>(scriptTrace_.fadesArmed().size());
      const auto &fade = scriptTrace_.fadesArmed().back();
      std::cout << "[panel] scene transition: fullscreen fade armed, bank=" << fade.bank
                << " rate=" << fade.rate
                << " rgb=0x" << std::hex << fade.packedRgb << std::dec << '\n';
    }
    if (scriptTrace_.battleBootCount() != 0 && reportedBattleBoots_ == 0)
    {
      reportedBattleBoots_ = 1;
      std::cout << "[panel] save point: mode 0x10 raised, save prompt up at frame " << frameCount_
                << '\n';
    }
    std::uint32_t locks = 0;
    for (const auto &entry : scriptTrace_.playerLocks())
    {
      locks += entry.second;
    }
    if (locks != 0 && reportedPlayerLocks_ == 0)
    {
      reportedPlayerLocks_ = 1;
      std::cout << "[panel] player control taken (0x6D); the lead sits in state 10"
                   " until the script releases it\n";
    }
  }

  void PortRuntime::reset()
  {
    memory_.clear();
    frameCount_ = 0;
    mapViewer_.resetCamera();
    resetLeadPlayerForLoadedMap();
  }

  // FUN_002192C0, the effect-pool walk. Its fifteen calls are the systems that
  // draw themselves in the same pass that steps them; the port keeps that order
  // and splits each one into a step here and a publish in publishSpriteQuads.
  void PortRuntime::FUN_002192c0_step_effect_pools(std::uint32_t frameTicks)
  {
    // FUN_00212F38, the first call in FUN_002192C0 and so the first of the
    // effect systems. The camera forward it wants is DAT_0058BEA0, which
    // FUN_00216AA0:436-447 builds as normalise(lookAt - (eye + 0.4 up)) and
    // publishOrientation keeps as the pose's forward. This used to rebuild it
    // from lookAt - eye, without the 0.4, which tilts it up; the battle logo,
    // six units out along the same vector, came out 0.48 too high against
    // PCSX2 until it was switched over.
    {
      const auto &eye = fieldCamera_.DAT_0058c0a8_eye();
      const auto &forward = fieldCamera_.pose().forward;
      const auto &lead = entityPool_.leadPlayer();
      DAT_0054f080_smoke_.FUN_00212f38_step(
          eye, forward, {lead.positionX20, lead.positionZ24, lead.positionY28},
          lead.height58, static_cast<std::int16_t>(lead.animationA0),
          DAT_003555b4_frameCounter_);
    }
    // FUN_0021A760 runs in the same half of the frame: it is walked from
    // the simulation and its quads are collected at publish time.
    DAT_00355a9c_dust_.FUN_0021a760_step(frameTicks);
    // FUN_0021AD98, the rain. FUN_002192C0 walks it before the haze field,
    // and like the haze field it cannot reach the entity pool or the terrain
    // on its own -- but unlike it, it needs the ground query *per record*
    // rather than once, so the probe goes in as a callback.
    {
      orphen::ported::entity::RainCameraFrame rainCamera;
      rainCamera.fGpffffb6d4_yaw = fieldCamera_.yawRadians();
      const auto &rainEye = fieldCamera_.pose().eye;
      rainCamera.DAT_0058c0a8_eyeX = rainEye.x;
      rainCamera.DAT_0058c0ac_eyeY = rainEye.y;
      rainCamera.DAT_0058c0b0_eyeZ = rainEye.z;

      std::optional<orphen::ported::entity::RainEntityAnchor> rainAnchor;
      const int rainEntity = DAT_00355ac0_rain_.uGpffffbb4c_entityIndex();
      if (rainEntity >= 0 && static_cast<std::size_t>(rainEntity) < entityPool_.slotCount())
      {
        const auto &host = entityPool_.slot(static_cast<std::size_t>(rainEntity));
        rainAnchor = orphen::ported::entity::RainEntityAnchor{
            host.positionX20, host.positionZ24, host.positionY28};
      }

      auto *rainMap = mapViewer_.loadedMap();
      DAT_00355ac0_rain_.FUN_0021ad98_step(
          frameTicks, rainCamera, rainAnchor, [this] { return FUN_00216868_random(); },
          [rainMap](float x, float y, float z) -> std::optional<float>
          {
            if (rainMap == nullptr)
            {
              return std::nullopt;
            }
            // FUN_00227798: the single-point ground query, asked from the
            // height the drop is currently at. A miss is what the original's
            // "no ground" answer stands for, and the caller treats it the
            // same way -- above the 64.0 sentinel, so no splash.
            const auto hit = FUN_00227070_sample_ground(*rainMap, x, y, z, 0.0f, 0.0f, 2u, 0u);
            if (!hit.found)
            {
              return std::nullopt;
            }
            return hit.height;
          });
    }
    // FUN_0021B648, the snow, immediately after the rain. Its ground query is
    // made once a frame, under the anchor, and only when an entity holds it.
    {
      orphen::ported::entity::SnowCameraFrame snowCamera;
      snowCamera.fGpffffb6d4_yaw = fieldCamera_.yawRadians();
      snowCamera.fGpffffb6d8_pitch = fieldCamera_.pitchRadians();
      const auto &snowEye = fieldCamera_.DAT_0058c0a8_eye();
      snowCamera.DAT_0058c0a8_eyeX = snowEye.x;
      snowCamera.DAT_0058c0ac_eyeY = snowEye.y;
      snowCamera.DAT_0058c0b0_eyeZ = snowEye.z;

      std::optional<orphen::ported::entity::SnowEntityAnchor> snowAnchor;
      const int snowEntity = DAT_00355ae0_snow_.DAT_00355adc_entityIndex();
      if (snowEntity >= 0 && static_cast<std::size_t>(snowEntity) < entityPool_.slotCount())
      {
        const auto &host = entityPool_.slot(static_cast<std::size_t>(snowEntity));
        snowAnchor = orphen::ported::entity::SnowEntityAnchor{
            host.positionX20, host.positionZ24, host.positionY28};
      }

      auto *snowMap = mapViewer_.loadedMap();
      DAT_00355ae0_snow_.FUN_0021b648_step(
          frameTicks, snowCamera, snowAnchor, [this] { return FUN_00216868_random(); },
          [snowMap](float x, float y, float z) -> float
          {
            // FUN_00227798, answering FUN_00227070's 128 when nothing is there.
            if (snowMap == nullptr)
            {
              return kNoGroundHeight;
            }
            return FUN_00227070_sample_ground(*snowMap, x, y, z, 0.0f, 0.0f, 2u, 0u).height;
          });
    }
    // FUN_0021BEF0, in the slot FUN_002192C0 gives it: after FUN_0021A760 and
    // before FUN_0021E5E0. The three pools between it and the snow in that
    // list are not ported. The entity branch is resolved here because the pool cannot
    // reach either the entity pool or the terrain.
    {
      orphen::ported::entity::HazeCameraFrame hazeCamera;
      hazeCamera.fGpffffb6d4_yaw = fieldCamera_.yawRadians();
      hazeCamera.fGpffffb6d8_pitch = fieldCamera_.pitchRadians();
      const auto &eye = fieldCamera_.pose().eye;
      hazeCamera.DAT_0058c0a8_eyeX = eye.x;
      hazeCamera.DAT_0058c0ac_eyeY = eye.y;
      hazeCamera.DAT_0058c0b0_eyeZ = eye.z;

      std::optional<orphen::ported::entity::HazeEntityAnchor> anchor;
      const int hazeEntity = DAT_00355b50_haze_.DAT_00355b4c_entityIndex();
      if (hazeEntity >= 0 && static_cast<std::size_t>(hazeEntity) < entityPool_.slotCount())
      {
        const auto &host = entityPool_.slot(static_cast<std::size_t>(hazeEntity));
        orphen::ported::entity::HazeEntityAnchor resolved;
        resolved.positionX20 = host.positionX20;
        resolved.positionY24 = host.positionZ24;
        // FUN_00227798(+0x20, +0x24, +0x4C): the single-point ground query,
        // sampled from the height the entity last stood on.
        resolved.FUN_00227798_groundHeight = host.groundHeight4c;
        if (const auto *loadedMap = mapViewer_.loadedMap(); loadedMap != nullptr)
        {
          resolved.FUN_00227798_groundHeight =
              FUN_00227070_sample_ground(*loadedMap, host.positionX20, host.positionZ24,
                                         host.groundHeight4c, 0.0f, 0.0f, 2u, 0u)
                  .height;
        }
        anchor = resolved;
      }
      DAT_00355b50_haze_.FUN_0021bef0_step(frameTicks, hazeCamera, anchor,
                                           [this] { return FUN_00216868_random(); });
    }
    // FUN_0021E5E0, in the slot FUN_002192C0 gives it: after FUN_0021A760
    // and before FUN_00220910. It steps and draws in one walk, so the step
    // records which particles survived and the publish pass turns that list
    // into quads -- the same split the two pools either side of it use.
    DAT_00355b58_spray_.FUN_0021e5e0_step(
        frameTicks, [this] { return FUN_00216868_random(); });
    // FUN_0021F1A8, immediately after it in FUN_002192C0. The camera frame is
    // only read on a restart, by the +0x42 particles FUN_0021EBE8 places.
    {
      orphen::ported::entity::FountainCameraFrame cameraFrame;
      cameraFrame.fGpffffb6d4_yaw = fieldCamera_.yawRadians();
      cameraFrame.fGpffffb6d8_pitch = fieldCamera_.pitchRadians();
      const auto &eye = fieldCamera_.pose().eye;
      cameraFrame.DAT_0058c0a8_eyeX = eye.x;
      cameraFrame.DAT_0058c0ac_eyeY = eye.y;
      cameraFrame.DAT_0058c0b0_eyeZ = eye.z;
      DAT_00355b60_fountain_.FUN_0021f1a8_step(frameTicks, cameraFrame);
    }
    // FUN_00220028, immediately after the fountain. It walks the emitters
    // first and the puffs second, and drops the gate once both counts are out.
    DAT_00355b6c_plumes_.FUN_00220028_step(frameTicks,
                                           [this] { return FUN_00216868_random(); });
    // FUN_00221398, the last effect pool FUN_002192C0 walks before the
    // screen passes.
    DAT_00355b80_gather_.FUN_00221398_step(frameTicks);
  }

  // The other half of the gate above. Six of the pools publish from a draw list
  // the step fills, so a frame that never steps them has to empty it by hand --
  // the original has no such list, it simply writes no packets. The three that
  // publish straight from their record arrays (FUN_002D3218's particles,
  // FUN_0021A760's dust and FUN_00220910's sparks) are gated in
  // publishSpriteQuads instead. No pool's records are touched either way.
  void PortRuntime::FUN_002192c0_clear_effect_pool_draws()
  {
    DAT_0054f080_smoke_.clearFrameDraws();
    DAT_00355ac0_rain_.clearFrameDraws();
    DAT_00355ae0_snow_.clearFrameDraws();
    DAT_00355b50_haze_.clearFrameDraws();
    DAT_00355b58_spray_.clearFrameDraws();
    DAT_00355b60_fountain_.clearFrameDraws();
    DAT_00355b6c_plumes_.clearFrameDraws();
    DAT_00355b80_gather_.clearFrameDraws();
  }

  bool PortRuntime::update(const InputSnapshot &input, std::uint32_t frameTicks)
  {
    // The object gallery holds the scene where it is: no frame counter, no
    // script, no actors. Only the shelf's animations step, at the same rate.
    if (galleryOpen())
    {
      gallery_->step(frameTicks);
      publishGallery();
      return !movieQuitRequested_;
    }
    // --scenario: last frame has fully run, so its expectations read now.
    checkScenarioExpectations();
    ++frameCount_;
    // DAT_003555b4 and DAT_003555b8. Three EE dumps read b8 == b4 * 32 exactly,
    // so b8 accumulates DAT_003555bc rather than counting frames -- a dropped
    // frame advances a wave phase by the time it actually took. Nothing writes
    // them in the decompiled sources, which is how they were pinned down.
    ++DAT_003555b4_frameCounter_;
    DAT_003555b8_tickCounter_ += frameTicks;
    // FUN_002000C0:205-207 runs FUN_00206560 straight after FUN_002239C8, in
    // every game mode. This update is FUN_002239C8 and has many exits, so the
    // tick that closes last frame is done here, ahead of anything in this one.
    soundEngine_.FUN_00206560_tick_music_ramps();
    soundEngine_.setFrame(frameCount_);
    // FUN_002239c8:22, ahead of the pad publish and of everything the frame
    // does. A scene change asked for last frame lands here, so no part of a
    // frame ever runs half on one scene and half on the next.
    //
    // Ahead of it, the release of last frame's full-screen quad. FUN_0025D0E0
    // puts it in *this* frame's packet list, so in the original a frame whose
    // callers stop asking for it -- the fade steppers, 0x89, the menu and save
    // dims -- is not covered at all. s03_e001's Sephy handoff depends on it:
    // the script steps a fade-out to black, swaps the lead, and ends without
    // ever fading back in.
    DAT_00571dc0_screenFade_.FUN_0025d0e0_set_overlay(0, 0);
    FUN_002239c8_service_scene_change(frameTicks);
    // The window was closed while a movie had it.
    if (movieQuitRequested_)
    {
      return false;
    }
    // FUN_0023b5d8's slot: the pad's analog magnitude is published before
    // anything downstream of it runs.
    DAT_003555e8_stickMagnitude_ = input.stickMagnitude;
    // FUN_002239c8:35-67, straight after FUN_0023B5D8: refill empty loadout
    // slots. Every frame, not at load -- the scene load above is the same
    // frame's, so a fresh scene is covered before anything reads the loadout.
    battleParty_.FUN_002239c8_fill_empty_loadout_slots(DAT_003551f4_sceneSection_);
    scriptTrace_.setFrame(static_cast<std::uint32_t>(frameCount_));
    dialogueStream_.setFrame(static_cast<std::uint32_t>(frameCount_));
    // FUN_00237de8's slot in the frame: the stream ages before the script runs,
    // so a slot polling opcode 0x35 sees this frame's answer.
    dialogueStream_.setExternalVoiceBusy(DAT_00356788_voiceHoldTicks_ != 0);
    dialogueStream_.update(frameTicks, sceneScript_.state());
    // The viewer's free camera and the follow-yaw easing still think in seconds.
    // One simulation step is one nominal frame, so hand them that directly
    // rather than wall-clock time -- this is what makes --frames deterministic.
    const float stepSeconds = orphen::ported::kNominalFrameSeconds *
                              (static_cast<float>(frameTicks) / static_cast<float>(orphen::ported::kNominalFrameTicks));
    mapViewer_.update(stepSeconds, input);

    if (input.captureSnapshotRequested ||
        (snapshotFrame_ != 0 && frameCount_ == snapshotFrame_))
    {
      writeDiagnosticSnapshot();
    }

    if (input.toggleSubprocDisplayRequested)
    {
      toggleSubprocDisplay();
      std::cout << "[debug] SCR SUBPROC DISP " << (subprocDisplayEnabled() ? "ON" : "OFF") << '\n';
    }

    applyDebugDamageKeys(input);
    applyScenarioSets();

    if (mapViewer_.loadedMapGeneration() != trackedMapGeneration_)
    {
      // A cycled map is a scene load, not just a new mesh: its script owns the
      // fog, the draw distance and the entity set, and its bundle owns the
      // models. resetLeadPlayerForLoadedMap alone left all of that on the
      // previous scene's values.
      //
      // The cycle is the port's stand-in for FUN_0022b300, which writes
      // DAT_003551ec = 0x2001 for every scene it walks to -- bit 0x20000 clear,
      // so DAT_003555d3 goes back to zero. Without that, a cycle taken after a
      // group-0xE handoff would keep the sticky flag up and go on reporting the
      // sending stage's prop bank for every scene after it.
      DAT_003555d3_groupEScene_ = false;
      // ...and 0x2001 is the rest of that word: bit 0x2000 puts the incoming
      // scene's own spawn into DAT_00325340 and bit 1 stands the lead on it,
      // which is what "walked here from the menu" means. Without it the cycle
      // would inherit whichever door warp staged a spawn last.
      DAT_003551ec_sceneRequest_ = 0x2001;
      loadSceneForCurrentMap();
      DAT_003551ec_sceneRequest_ = 0;
    }
    // FUN_002239C8:126 again, for the other two modes the port now reaches.
    // PTR_FUN_00318A88 slots 4 and 5 are the field menu, and their handlers are
    // the draw tail plus FUN_002192C0 and nothing else -- so every simulation
    // step below is skipped while the panel is up. Latched at the top of the
    // frame rather than read per call site, because FUN_00224FF0 raises the
    // mode *later in this same frame*: the frame a press opens the panel on
    // still runs in full, the way FUN_002239C8's single test makes it.
    const bool menuFrame = fieldMenu_.open();
    if (!menuFrame)
    {
      fieldMenu_.clearDrawn();
    }
    // And slot 12, the area map. FUN_00224418 is shorter still than the two
    // menu handlers: no FUN_0020F3E0, no FUN_002192C0 and no FUN_0020C290, so
    // where the menu leaves the effect pools running the map stops those too.
    const bool mapFrame = areaMap_.open();
    // And slot 3, the Equip screen: FUN_0022E910 in place of the whole field
    // simulation -- but with FUN_002261E0 after it, which the other three
    // leave out. That walk is the animation step as well as the physics, so
    // the flags below let it through for this mode alone.
    const bool equipFrame =
        DAT_00354d2c_gameMode_ == static_cast<std::uint32_t>(orphen::ported::scene::kGameModeEquipScreen);
    if (!equipFrame)
    {
      equipDrawn_ = false;
    }
    // And slots 0x10 and 0x11, the save prompt and the wait after its Yes.
    // Both end in FUN_00224218, so -- like the Equip screen -- FUN_002261E0
    // runs under them, and like the menu the effect pools do too. Raised on
    // arrival (slot 0xF) they do not, and nothing runs but the prompt itself;
    // saveFieldTail below is that difference.
    const bool saveFrame =
        DAT_00354d2c_gameMode_ ==
            static_cast<std::uint32_t>(orphen::ported::scene::kGameModeArrivalSavePrompt) ||
        DAT_00354d2c_gameMode_ == static_cast<std::uint32_t>(orphen::ported::scene::kGameModeSavePrompt) ||
        DAT_00354d2c_gameMode_ == static_cast<std::uint32_t>(orphen::ported::scene::kGameModeSaveWait);
    if (!saveFrame)
    {
      savePrompt_.clearDrawn();
    }
    // And slot 2, the field pause. FUN_00224320 is the draw tail alone, less
    // even than the menu: no FUN_002192C0, so the effect pools stop as well.
    const bool pauseFrame =
        DAT_00354d2c_gameMode_ == static_cast<std::uint32_t>(orphen::ported::scene::kGameModePause);
    if (!pauseFrame)
    {
      pauseDrawn_ = false;
      battlePause_.clearDrawn();
    }
    // And slot 1, the battle pause's way in: 0x00224268 sets its panel up,
    // raises mode 2 and ends in FUN_00224218.
    const bool pauseMenuOpenFrame =
        DAT_00354d2c_gameMode_ == static_cast<std::uint32_t>(orphen::ported::scene::kGameModePauseMenu);
    // Everything below that either handler leaves out, which is the whole
    // simulation half of the frame.
    const bool uiFrame = menuFrame || mapFrame || equipFrame || saveFrame || pauseFrame || pauseMenuOpenFrame;
    // A pause frame that ends in FUN_00224218 -- mode 1's, and the one Start
    // resumes on: FUN_002261E0 and the effect pools run, as under the save
    // prompt.
    bool pauseFieldTail = false;
    bool saveFieldTail = false;

    auto *loadedMap = mapViewer_.loadedMap();
    if (loadedMap != nullptr)
    {
      // The player moves relative to the camera's yaw from the previous frame,
      // then the camera follows the new position -- the same one-frame ordering
      // the original has, since FUN_00251ed8 runs before FUN_00216aa0.
      const float cameraYaw = fieldCamera_.yawRadians();
      const orphen::ported::psm2::Vec3 forwardBasis{std::cos(cameraYaw), std::sin(cameraYaw), 0.0f};
      const orphen::ported::psm2::Vec3 rightBasis{std::sin(cameraYaw), -std::cos(cameraYaw), 0.0f};
      const orphen::ported::psm2::Vec3 movementRequest{
          rightBasis.x * input.moveX + forwardBasis.x * input.moveY,
          rightBasis.y * input.moveX + forwardBasis.y * input.moveY,
          0.0f};

      // FUN_002239c8's order: FUN_0025b778 (the script tick) runs before the
      // lead player update, FUN_00239ce0 (the actors) after it, and
      // FUN_0025b918 (the late object-script slots) after that. The camera,
      // FUN_00216aa0, comes last.
      // FUN_002245d8, the mode 6 frame, runs FUN_00251ed8 and FUN_00239ce0 and
      // nothing else from the field frame -- no FUN_0025b778, no FUN_0025b918
      // and, crucially, no FUN_00216aa0. That last omission is what leaves a
      // cutscene camera where FUN_00217d70 put it.
      const bool cutsceneFrame = DAT_00354d2c_gameMode_ == orphen::ported::player::kGameModeCutscene;

      // --arm-stream, applied just before the tick that will first pay it out.
      // This is what a floor panel's body does with opcode 0xA1: set channel
      // 0's cursor and zero its timer.
      if (setWorkPending_ && frameCount_ >= setWorkFrame_ && sceneScript_.loaded() &&
          setWorkIndex_ < orphen::ported::script::SceneScriptState::kWorkWordCount)
      {
        setWorkPending_ = false;
        sceneScript_.state().DAT_00355060_work[setWorkIndex_] = setWorkValue_;
        std::cout << "[set-work] work[" << setWorkIndex_ << "] = " << setWorkValue_
                  << " at frame " << frameCount_
                  << " -- a harness probe, not something the game does here.\n";
      }
      // --enemy-hp. +0x12A is the live hit-point field FUN_0025BAE8's record
      // fills at spawn; writing it is how a headless run reaches a boss phase
      // it cannot fight its way to.
      std::erase_if(pendingEnemyHp_, [this](const auto &probe)
      {
        if (frameCount_ < probe.frame)
        {
          return false;
        }
        if (probe.slot < orphen::ported::entity::kEntitySlotCount)
        {
          auto &target = entityPool_.slot(probe.slot);
          const std::uint16_t before = target.staggerTimer12a;
          target.staggerTimer12a = static_cast<std::uint16_t>(probe.value);
          std::cout << "[enemy-hp] slot " << probe.slot << " type 0x" << std::hex
                    << target.typeId00 << std::dec << " hp " << before << " -> "
                    << probe.value << " at frame " << frameCount_
                    << " -- a harness probe, not something the game does here.\n";
        }
        return true;
      });
      if (sceneScript_.loaded())
      {
        std::erase_if(pendingEventFlags_, [this](const auto &probe)
        {
          if (frameCount_ < probe.second)
          {
            return false;
          }
          sceneScript_.state().FUN_002663a0_setEventFlag(probe.first);
          std::cout << "[set-event-flag] " << probe.first << " raised at frame " << frameCount_
                    << " -- a harness probe, not something the game does here.\n";
          return true;
        });
      }
      if (armStreamPending_ && frameCount_ >= armStreamFrame_ && sceneScript_.loaded())
      {
        armStreamPending_ = false;
        auto &channel = sceneScript_.state().DAT_00571e40_eventChannels[0];
        channel.cursor = armStreamOffset_;
        channel.timer = 0;
        std::cout << "[arm-stream] channel 0 <- 0x" << std::hex << armStreamOffset_ << std::dec
                  << " at frame " << frameCount_ << '\n';
      }

      // uGpffffb686, kept so FUN_002559E8's skip test can read it from a hook
      // installed once at construction. **Published before the module hook**:
      // FUN_002239C8 refreshes the pad word near the top of the frame and does
      // not reach `(*DAT_0032536c)(4)` until well after it. It used to be
      // written after the script tick, which left every reader of it a whole
      // simulation step behind -- module 12's "press START" among them.
      uGpffffb686_pressedPad_ = static_cast<std::uint16_t>(input.rawPressedPad);

      // FUN_002239C8:129-130 -- `(*DAT_0032536c)(4); FUN_0025b778();`. The
      // scene module's per-frame hook runs **before** the script tick, not
      // after it. The port had it a step later, down by the player update,
      // which puts a whole frame between a script raising a flag the module
      // answers and the module answering it. s01_e014's camera zones are a
      // three-flag handshake between exactly those two, so the order is not
      // cosmetic.
      //
      // Still not gated the way the original gates it: FUN_002239C8:126 leaves
      // for FUN_002241E0 whenever DAT_00354D2C is non-zero at all, where the
      // port tests for the modes it has handlers for -- 6, the cutscene, and
      // now 4 and 5, the field menu. The remaining eleven are unreached.
      islandMapPad_.uGpffffb684_held = static_cast<std::uint16_t>(input.rawHeldPad);
      islandMapPad_.uGpffffb686_pressed = uGpffffb686_pressedPad_;
      islandMapPad_.DAT_003555ec_cameraAngle = input.cameraStickAngle;
      islandMapPad_.DAT_003555f0_cameraMagnitude = input.cameraStickMagnitude;
      if (!uiFrame)
      {
        // Ahead of the script tick: opcode 0xCF tests a trap's boxes there.
        orphen::ported::entity::hitDebugBoxes().clear();
        DAT_00355de0_quarisAura_.clearDraws();
        FUN_0032536c_scene_module(4, frameTicks);
      }

      if (!uiFrame && !cutsceneFrame && runScriptTick_ && sceneScript_.loaded())
      {
        sceneScript_.FUN_0025b778_run_tick(scriptEnvironment(frameTicks), scriptTrace_);
        reportTickHalt("tick");
      }

      // Raw pad 0x0040 is Cross, the confirm button. The original tests the
      // same bit in the *mapped* pressed word (uGpffffb68a = DAT_003555fa);
      // Cross maps through to the same position, and the port has no mapping
      // table, so the raw bit stands in.
      constexpr std::uint16_t kRawPadCross = 0x0040;
      // FUN_0023b5d8's tail. The remap table at DAT_00571A50 is the identity in
      // both EE dumps, so a mapped action bit *is* the raw pad bit and the pad
      // word can be pushed as-is: 0x80 Square is jump, 0x20 Circle is attack,
      // 0x10 Triangle is use. The push has to happen every step, including the
      // catch-up steps of a slow frame, or the eight-frame window would be
      // measured in render frames rather than in simulation ones.
      DAT_00342a70_mappedActions_.FUN_0023b5d8_push(input.rawHeldPad, input.rawPressedPad);
      // FUN_002239c8:117. The battle module replaces the field controller
      // outright -- FUN_00249610 instead of FUN_00251ed8 -- once the scene has
      // raised DAT_003555d3 (a section-14 scene) and opcode 0xBD method 2 has
      // set bit 0 of sGpffffb052, so the pad's movement request above is never
      // spent and the player does not walk on the stick.
      //
      // It replaces the *controller* and nothing else. FUN_002261E0 still runs
      // slot 0's physics, from a loop over the whole pool further down the
      // frame -- see the call after the path followers below.
      if (menuFrame)
      {
        // FUN_002241E0's slot. Neither FUN_00249610 nor FUN_00251ED8 is in
        // either menu mode's handler, so the lead is not driven at all; the
        // panel's own step stands in for the whole simulation half of the
        // frame.
        orphen::ported::scene::FieldMenuPad menuPad;
        menuPad.uGpffffb684_held = static_cast<std::uint16_t>(input.rawHeldPad);
        menuPad.uGpffffb686_pressed = static_cast<std::uint16_t>(input.rawPressedPad);
        menuPad.uGpffffb68e_stickDirection = static_cast<std::uint16_t>(input.rawStickDirection);
        const orphen::ported::scene::FieldMenuStep menuStep =
            fieldMenu_.step(menuPad, frameTicks);
        if (menuStep.cue >= 0)
        {
          soundEngine_.FUN_00267d38_play_flat(static_cast<std::uint16_t>(menuStep.cue));
        }
        if (menuStep.equipScreen)
        {
          std::cout << "[menu] selected " << fieldMenu_.uGpffffae34_selected() << " \""
                    << fieldMenu_.label(fieldMenu_.uGpffffae34_selected())
                    << "\" -- game mode 3 at frame " << frameCount_ << '\n';
        }
        if (menuStep.confirmed >= 0)
        {
          // FUN_00231958:36, `iGpffffbcbc = PTR_FUN_0031C3C0[selected](0)`. Six
          // of the seven submenus behind that table are not ported, so the
          // selection is reported and the panel stays up.
          std::cout << "[menu] selected " << menuStep.confirmed << " \""
                    << fieldMenu_.label(menuStep.confirmed)
                    << "\" -- FUN_0031C3C0 handler not ported\n";
        }
        if (menuStep.returnToTitle)
        {
          // FUN_00232FA8:48. Inside the handler, so ahead of its own dim --
          // the fade it arms applies at level 0 and the dim still wins this
          // frame.
          FUN_00237a08_return_to_title();
        }
        if (menuStep.dimScreen)
        {
          // FUN_00232FA8:58, `FUN_0025D0E0(0x60000000, 1)`.
          DAT_00571dc0_screenFade_.FUN_0025d0e0_set_overlay(
              orphen::ported::scene::kReturnToTitleDimColour,
              orphen::ported::scene::kReturnToTitleDimAlpha);
        }
        if (menuStep.closed)
        {
          // FUN_002241D8: back to the field frame, and FUN_0023BAE8 wipes the
          // 64-entry action ring so the Triangle that closed the panel cannot
          // be spent by FUN_0023B890's eight-frame window on the way out.
          DAT_00354d2c_gameMode_ = orphen::ported::player::kGameModeField;
          DAT_00342a70_mappedActions_.reset();
          std::cout << "[menu] closed\n";
        }
        else
        {
          DAT_00354d2c_gameMode_ = static_cast<std::uint32_t>(fieldMenu_.DAT_00354d2c_mode());
        }
      }
      else if (pauseFrame)
      {
        // FUN_00224320. Neither player controller runs.
        // When it ends in FUN_00224218, FUN_002261E0 runs from its usual slot
        // below.
        pauseFieldTail = FUN_00224320_step_pause(input, frameTicks);
      }
      else if (pauseMenuOpenFrame)
      {
        // 0x00224268, then its FUN_00224218 tail.
        FUN_00224268_open_battle_pause();
        pauseFieldTail = true;
      }
      else if (saveFrame)
      {
        // 0x00224BA8 / 0x00224E68 ahead of their FUN_00224218 tail. Neither
        // player controller runs; FUN_002261E0 does, from its slot below.
        saveFieldTail = FUN_00224ba8_step_save_prompt(input, frameTicks);
      }
      else if (equipFrame)
      {
        // 0x002244C8's first call. Neither player controller runs.
        FUN_0022e910_equip_screen(input, frameTicks);
      }
      else if (mapFrame)
      {
        // FUN_00208EE8's fork. FUN_00214300 is the map's whole simulation: the
        // orbit camera, the marker's scale and the key light, and nothing else
        // moves for as long as the view is up.
        FUN_00214300_step_area_map(input, frameTicks);
      }
      else if (battleParty_.battleActive(DAT_003555d3_groupEScene_))
      {
        orphen::ported::battle::FUN_00249610_battle_character_update(battleUpdateEnvironment(frameTicks), 0);
      }
      else
      {
        leadPlayer_.update(frameTicks,
                           movementRequest,
                           input.stickMagnitude,
                           input.stickAngle,
                           DAT_00342a70_mappedActions_.FUN_0023b890_recent(8),
                           // uGpffffb688 / uGpffffb09c: the frame just pushed,
                           // which is what FUN_00251ED8 is handed.
                           DAT_00342a70_mappedActions_.FUN_0023b890_recent(1),
                           // FUN_0023b890(10), the combo window.
                           DAT_00342a70_mappedActions_.FUN_0023b890_recent(10),
                           // cGpffffb66a, held on the same way
                           // updateOriginalDebugOverlay holds it -- there is
                           // still no way into the debug byte from the harness,
                           // so the moon jump is always available.
                           true,
                           (input.rawPressedPad & kRawPadCross) != 0,
                           loadedMap,
                           [this] { return runInteractionProbe(); });
      }

      // FUN_002239C8:131, `FUN_00224FF0()` -- immediately after the player
      // controller. It is what reads Up or Down and raises game mode 4, and
      // Left and raises mode 12.
      if (!uiFrame)
      {
        FUN_00224ff0_field_menu_gate(input);
      }

      // FUN_00224418:12-17, at the tail of the mode-12 handler: Cross or Left
      // newly pressed drops the mode and pops every global FUN_00213EF0
      // pushed. It sits *after* the draw calls in the original, so the frame
      // the press lands on is still drawn as a map frame -- which is what
      // running it here, after this frame has already taken its camera,
      // reproduces.
      if (mapFrame &&
          (input.rawPressedPad & orphen::ported::scene::kAreaMapExitMask) != 0)
      {
        FUN_002141d8_close_area_map();
        DAT_00354d2c_gameMode_ = orphen::ported::player::kGameModeField;
        // FUN_0023BAE8 by way of FUN_002241D8, so the Cross that closed the
        // view is not still in the ring for FUN_0023B890 to spend on the way
        // out.
        DAT_00342a70_mappedActions_.reset();
      }

      // FUN_002446e8 must land before the actor loop: it writes the movement
      // request at +0x30/+0x34 and the physics inside that loop is what spends
      // it. Run the other way round and every path-driven step is a frame late
      // and gets cleared before it is applied.
      if (!uiFrame)
      {
        pathFollowers_->FUN_002446e8_update(entityPool_, frameTicks);
      }

      // **FUN_002261E0 walks every pool slot, slot 0 included**, and it sits
      // after both the controller branch and FUN_0023FD30 (which is what steps
      // the path followers) -- and after FUN_00208450. The lead's half runs
      // from that slot below, in battle as well: with nothing running it in
      // battle, the request FUN_002446E8 had just written was never spent,
      // which is what made Orphen hop on the spot in s14_e002 (state 120's
      // return walk moved nobody and "arrived" three frames later).

      // --place-slot. Debug scaffolding, applied just before the actor loop so
      // a behaviour sees the entity where the flag put it. Nothing in the
      // original does this; it exists so contact between two entities can be
      // set up on demand instead of waiting for a scene to arrange it.
      for (const auto &placed : placedSlots_)
      {
        if (uiFrame)
        {
          break;
        }
        if (placed.slot < 0 ||
            static_cast<std::size_t>(placed.slot) >= orphen::ported::entity::kEntitySlotCount)
        {
          continue;
        }
        if (frameCount_ < placed.firstFrame || frameCount_ > placed.lastFrame)
        {
          continue;
        }
        auto &entity = entityPool_.slot(static_cast<std::size_t>(placed.slot));
        entity.positionX20 = placed.position.x;
        entity.positionZ24 = placed.position.y;
        entity.positionY28 = placed.position.z;
        // And the ground under it, the way opcode 0x55 resamples it: physics
        // only queries for a horizontal move, so a body put down and left
        // standing would otherwise keep the +0x4C of wherever it came from.
        if (loadedMap != nullptr)
        {
          const auto sample = FUN_00227070_sample_ground(
              *loadedMap, entity.positionX20, entity.positionZ24, entity.positionY28, entity.height58,
              entity.radius54, entity.halfword04, entity.rejectTerrainMask74);
          if (sample.found)
          {
            entity.groundHeight4c = sample.height;
            entity.groundPrimitive0a = sample.packedPrimitive;
            entity.flagWord6c = sample.terrainFlagsWinning;
            entity.flagWord70 = sample.terrainFlagsAll;
            const auto support = orphen::ported::entity::FUN_00228cf0_entity_support(
                entityPool_, static_cast<std::size_t>(placed.slot), entity.positionX20,
                entity.positionZ24, entity.positionY28, entity.radius54, entity.halfword04);
            if (support.height > sample.height)
            {
              entity.groundHeight4c = support.height;
              entity.interactTarget68 = support.slot;
              entity.collisionFlags0c |= 0x0100u;
            }
          }
        }
      }

      if (!uiFrame)
      {
        orphen::ported::entity::FUN_00239ce0_update_actors(actorEnvironment(frameTicks), actorTrace_);
      }

      // FUN_002239C8:126 -- `if (iGpffffadbc != 0) { FUN_002241E0(); goto ... }`.
      // A non-zero DAT_00354D2C hands the frame to the mode table, and mode 6,
      // the one FUN_00254DB0 installs for the chest cutscene, is FUN_002245D8:
      // the same draw tail as FUN_00224218 with FUN_002192C0 -- and FUN_002D3218
      // above it -- left out. Nothing in the effect group is stepped and nothing
      // emits a packet for the length of the cutscene, which is why the retail
      // game's chest sits in a black room with no rain and no haze.
      //
      // Confirmed on hardware: with the chest open DAT_00354D2C reads 6, and the
      // rain pool's live count and gate at 0x00355AA0 are unchanged across the
      // whole cutscene. The records are frozen, not freed, so the rain comes
      // back exactly where it was the frame the mode goes home.
      // **FUN_002192C0 is in both menu handlers.** 0x00224570 and 0x00224518
      // both end `... FUN_0020F3E0, FUN_002192C0, FUN_0020C290`, so the effect
      // pools keep stepping while the panel is up even though nothing else
      // does -- rain outside a window goes on falling. FUN_002D3218, the
      // impact-dust pool above it, is *not* in either handler.
      if (DAT_00354d2c_gameMode_ == orphen::ported::player::kGameModeField || menuFrame ||
          saveFieldTail || pauseFieldTail)
      {
        if (!uiFrame)
        {
          // FUN_002d3218, in the slot FUN_002239c8:125 gives it -- immediately
          // after FUN_00239ce0, so a burst spawned by a behaviour this frame
          // gets its first step on the next one rather than on the frame it was
          // seeded.
          //
          // FUN_002D3320 -- the game over's spark column -- reads the lead and
          // its bone palette on every seed, which the pool cannot see, so it
          // arrives as a context rather than as globals.
          orphen::ported::entity::GameOverDustContext dust;
          dust.DAT_0058bffc_leadScale = entityPool_.leadPlayer().scale14c;
          dust.FUN_00216868_random = [this] { return FUN_00216868_random(); };
          dust.FUN_0020dc88_bone_point =
              [this](std::size_t bone, const orphen::ported::psm2::Vec3 &localOffset)
          {
            const auto &lead = entityPool_.leadPlayer();
            const orphen::ported::psm2::Vec3 fallback{lead.positionX20, lead.positionZ24,
                                                      lead.positionY28 + lead.height58 * 0.5f};
            if (DAT_00357e00_bonePalettes_.empty())
            {
              return fallback;
            }
            return orphen::ported::model::FUN_0020dc88_bone_point(
                DAT_00357e00_bonePalettes_[0], bone, localOffset, fallback);
          };
          DAT_00355620_particles_.FUN_002d3218_step(frameTicks, &dust);
        }
        FUN_002192c0_step_effect_pools(frameTicks);
      }
      else
      {
        FUN_002192c0_clear_effect_pool_draws();
      }

      // FUN_0023fd30's first two calls, ahead of its own battle tests.
      if (!uiFrame)
      {
        DAT_00573a30_swarmDust_.FUN_00288368_step(frameTicks,
                                                  [this] { return FUN_00216868_random(); });
        DAT_00355d94_swarmWake_.FUN_00286780_step(entityPool_, frameTicks,
                                                  [this] { return FUN_00216868_random(); });
      }
      else
      {
        DAT_00573a30_swarmDust_.clearDraws();
        DAT_00355d94_swarmWake_.clearDraws();
        DAT_00355de0_quarisAura_.clearDraws();
      }

      // FUN_002239c8:129 -> FUN_0023fd30 -> FUN_002462c8. The command input
      // runs *after* the actor loop, not before it, so a press is read against
      // the state the character is in at the end of the frame.
      //
      // FUN_0023fd30's own body -- the 19-opcode battle VM at PTR_LAB_0031d118
      // that steps the master battle script and every member's AI -- is not in
      // this slice. FUN_00243f80 installs those scripts on members *other* than
      // 0, so the player's control block has none and the player path does not
      // need the VM. --battle-report says so rather than leaving it silent.
      if (!uiFrame && battleParty_.battleRunning())
      {
        // FUN_0023fd30:42. The first thing the battle tick does is recount the
        // actor table and drop any binding whose entity has gone -- so a target
        // can never outlive the thing it was aimed at by a frame.
        battleEncounter_.FUN_0023fc08_bind(entityPool_);

        // FUN_0023fd30:43-46 and :354-375. **The countdown is tested before it
        // is stepped**, and the two arms are exclusive: a zero countdown runs
        // the master script and the command input and returns, and a non-zero
        // one steps it and, on the frame it lands, hands out the 0x192 cursors.
        // So the frame the cursors appear is the last frame with no command
        // input, not the first frame with one.
        const bool countdownSpent = battleEncounter_.sGpffffb054_countdown() == 0;
        if (!countdownSpent)
        {
          battleParty_.FUN_0023fd30_pre_battle(battleEnvironment(), battleEncounter_, frameTicks);
        }

        // FUN_0023fd30:44-53. Once the countdown is spent the master battle
        // script runs, one step a frame, and :57-130 then steps every actor's
        // own AI script and re-aims any record whose target has gone.
        //
        // **The countdown gates the command input too.** FUN_002462C8 sits at
        // :350, inside this same `sGpffffb054 == 0` block and after an early
        // `return` -- so on the frame the countdown lands, the cursors spawn
        // and the command input does *not* run. See the note below for what
        // that one frame is worth.
        if (countdownSpent)
        {
          const auto vm = battleVmEnvironment(static_cast<std::uint32_t>(frameTicks));

          orphen::ported::battle::gBattleVmTraceFrame = frameCount_;
          const auto step = battleEncounter_.FUN_0023fd30_step_master_script(vm);
          if (step.halted && !battleMasterHaltReported_)
          {
            battleMasterHaltReported_ = true;
            std::cout << "[battle] master script halted: unimplemented VM opcode "
                      << static_cast<int>(step.haltOpcode) << " at 0x" << std::hex
                      << step.haltOffset << std::dec << "\n";
          }

          // FUN_0023fd30:57-130. The per-actor loop, in its own slot right
          // after the master one and before FUN_002462C8 -- so an order the
          // master script hands out this frame is acted on by its actor on the
          // next one, and the player's command input is read last of all.
          const auto actorStep = battleEncounter_.FUN_0023fd30_step_actor_scripts(vm);
          if (actorStep.halted && !battleActorHaltReported_)
          {
            battleActorHaltReported_ = true;
            std::cout << "[battle] actor script halted: unimplemented VM opcode "
                      << static_cast<int>(actorStep.haltOpcode) << " at 0x" << std::hex
                      << actorStep.haltOffset << std::dec << "\n";
          }
          battleActionsRequested_ +=
              actorStep.actionsRequested + step.actionsRequested;
          battleActionsRefused_ += actorStep.actionsRefused + step.actionsRefused;

          // FUN_0023fd30:156-193. The party control blocks' own scripts, last
          // of the three loops.
          const auto partyStep = battleEncounter_.FUN_0023fd30_step_party_scripts(vm);
          if (partyStep.halted && !battleActorHaltReported_)
          {
            battleActorHaltReported_ = true;
            std::cout << "[battle] party script halted: unimplemented VM opcode "
                      << static_cast<int>(partyStep.haltOpcode) << " at 0x" << std::hex
                      << partyStep.haltOffset << std::dec << "\n";
          }
          battleActionsRequested_ += partyStep.actionsRequested;
          battleActionsRefused_ += partyStep.actionsRefused;

          // FUN_0023fd30:286-300. **The battle is over.** Once the VM's opcode
          // 5 sub-op 6 has raised bit 8, every member not already idle or on
          // its way home is sent home (pending 0x87 over current 6), and the
          // tick returns before the auto-retarget and the command input -- the
          // player has no more say.
          if ((battleParty_.DAT_00354fc2() & 8u) != 0)
          {
            auto &tables = battleParty_.tables();
            for (std::int32_t member = 0; member < battleParty_.DAT_00354ebc_memberCount() &&
                                          member < static_cast<std::int32_t>(
                                                       orphen::ported::battle::kControlBlockCount);
                 ++member)
            {
              const std::uint32_t block = orphen::ported::battle::BattleTables::controlBlock(
                  static_cast<std::uint32_t>(member));
              const std::uint8_t current =
                  tables.read<std::uint8_t>(block + orphen::ported::battle::control::kCurrentAction0f);
              if (current != 0x06 && current != 0x87)
              {
                tables.write<std::uint8_t>(block + orphen::ported::battle::control::kPendingAction0e, 0x87);
                tables.write<std::uint8_t>(block + orphen::ported::battle::control::kCurrentAction0f, 0x06);
              }
            }
          }
          else
          {
            // FUN_0023fd30:303-346, the companions' auto-target, between the
            // battle-over test and the command input.
            battleEncounter_.FUN_0023fd30_retarget_party(vm);

            // FUN_0023fd30:350. **This frame of delay is load-bearing.** The
            // cursors are spawned on animation 13 by the block below, and
            // FUN_002d73e8 only moves a cursor off 13 through its "not the
            // player's target" branch. Run the command input before the cursors
            // exist and the player already owns a target when they appear, so
            // *that* cursor sits out all eight columns of animation 13 at four
            // frames each -- 32 frames -- before it can reach the 12-frame
            // grow-in. Run it a frame later, as the original does, and every
            // cursor including the target's is switched to 10 on its first frame
            // and the grow-in starts immediately.
            orphen::ported::battle::CommandInputEnvironment commandInput;
            commandInput.party = &battleParty_;
            commandInput.encounter = &battleEncounter_;
            commandInput.pool = &entityPool_;
            commandInput.DAT_003555f4_heldPad = static_cast<std::uint16_t>(input.rawHeldPad);
            commandInput.DAT_003555f6_pressedPad = static_cast<std::uint16_t>(input.rawPressedPad);
            commandInput.DAT_00355600_pressedPad2 =
                static_cast<std::uint16_t>(input.rawPressedStickDirection);
            commandInput.frameTicks = frameTicks;
            commandInput.FUN_00216868_random = [this] { return FUN_00216868_random(); };
            orphen::ported::battle::FUN_002462c8_battle_command_input(commandInput);
          }
        }
        sampleBattleTrace(input.rawHeldPad);
      }

      // DAT_00356788 counts the clip out. The original clears its flag when the
      // stream ends; the port spends the clip's own length so the release shout
      // is dropped for a short charge exactly as the original drops it.
      //
      // **Outside the battle block.** FUN_00206A90 is the sound driver's own
      // "a voice is still playing" answer and has nothing to do with battle
      // mode; script opcode 0x137 polls it too, and s14_e001's post-victory
      // ladder waits on the narration line *after* the battle has been torn
      // down. Counting down only while a battle was running left that wait
      // spinning forever.
      if (!uiFrame)
      {
        DAT_00356788_voiceHoldTicks_ = DAT_00356788_voiceHoldTicks_ > frameTicks
                                           ? DAT_00356788_voiceHoldTicks_ - frameTicks
                                           : 0u;
      }

      // FUN_00208450, in its own slot in FUN_002239c8: after FUN_00239ce0 and
      // before FUN_0025b918's late slots. It spends whatever the tick wrote
      // into the collision groups' channels -- the doors of opcodes 0x7D/0x7E,
      // and s01_e012's sea, which opcode 0xBE rolls through FUN_002676d8.
      //
      // It has to run even on a frame nothing wrote to, because the loader
      // seeds every group's dirty byte with 3: the first pass is what applies
      // the identity transform and fills the derived bounds, normals and the
      // 0x10000 dynamic bit that FUN_00227840's second loop reads.
      const auto runCollisionGroups = [&]()
      {
        if (auto *loadedMapForGroups = mapViewer_.loadedMap())
        {
          // The return value is DAT_003555d0: how many collision groups had a
          // live dirty byte this frame. FUN_002262c0:112 reads it as a flag, and
          // it is what lets a stationary actor resample the floor and be pushed
          // out of anything a moving door or the sea has swallowed.
          auto &lead = entityPool_.leadPlayer();
          const orphen::ported::psm2::CollisionGroupRider rider{
              lead.groundPrimitive0a,
              lead.collisionFlags0c,
              {lead.positionX20, lead.positionZ24, lead.positionY28},
              &lead.desiredDeltaX30,
              &lead.desiredDeltaZ34,
              &lead.facingRadians5c};
          DAT_003555d0_collisionGroupMoved_ =
              orphen::ported::psm2::FUN_00208450_update_collision_groups(*loadedMapForGroups, &rider) != 0;
          if (DAT_003555d0_collisionGroupMoved_)
          {
            ++DAT_003555d0_liveFrames_;
          }


          // FUN_00208F28: step the map's UV animation, gated on iGpffffb788
          // (DAT_003556F8) being non-null, immediately before FUN_00209140 walks
          // the primitives. This is the rain outside the windows and the flicker
          // on the lantern glows -- an offset added to baked coordinates, which
          // is why none of the geometry or texture state ever changes.
          orphen::ported::psm2::FUN_00225940_step_uv_animation(
              loadedMapForGroups->DAT_003556f4_uvAnimation, frameTicks);
        }
      };

      // FUN_002239c8:135. FUN_002261e0 is the very next call after
      // FUN_00208450, so the physics walk reads DAT_003555d0 on the same frame
      // it was set. It runs unconditionally -- the original does not gate it on
      // a map being present.
      // Neither menu handler runs it: both jump from FUN_00208450 straight to
      // FUN_00208EE8, so a body left mid-fall stays where it is. The Equip
      // screen's handler does run it, second, right after FUN_0022E910.
      const auto runPhysics = [&]()
      {
        if (uiFrame && !equipFrame && !saveFieldTail && !pauseFieldTail)
        {
          return;
        }
        // Slot 0 first, as FUN_002261E0's walk starts there. It used to run at
        // the end of the lead controller, ahead of FUN_00208450, so on a lift
        // the lead sampled last frame's floor -- and on s05_e013's first frame,
        // the lift before the start entry lowered it, and fell through.
        leadPlayer_.FUN_002261e0_step_physics(frameTicks, loadedMap);
        orphen::ported::entity::FUN_002261e0_update_physics(actorEnvironment(frameTicks));
      };

      // Only the field frame, FUN_002239C8:134-135, moves the groups before
      // the physics. FUN_002245D8 (the cutscene frame, :8-9) and FUN_00224218
      // (the pause, save prompt and Equip tail, :5-6) run FUN_002261E0 first,
      // so a body there lands on where a group was left last frame.
      if (!uiFrame && !cutsceneFrame)
      {
        runCollisionGroups();
        runPhysics();
      }
      else
      {
        runPhysics();
        runCollisionGroups();
      }

      // FUN_002239c8:134-138 -- FUN_00208450, the physics pass, FUN_00224060,
      // then the late slots. The lead's breadcrumb goes down after it has
      // finished moving for the frame and before anything can read it back.
      if (!uiFrame)
      {
        FUN_00224060_record_lead_trail();
      }

      if (!uiFrame && !cutsceneFrame && runScriptTick_ && sceneScript_.loaded())
      {
        sceneScript_.FUN_0025b918_run_late_slots(scriptEnvironment(frameTicks), scriptTrace_);
        reportTickHalt("late slots");
        reportPanelActivity();
      }

      // The scene's lighting and fog are script globals, and FUN_00200e38
      // rebuilds VU1's lighting VIF packets from them on *every* frame -- so a
      // script that rewrites them per tick is rewriting what the next frame is
      // lit by. This used to run only at scene load, which threw away all
      // 13,002 of s01_e012's per-frame 0x97 writes and left the scene lit by
      // whatever the load-time entry happened to leave behind.
      applySceneEnvironment();

      // Behaviors can move and turn entities, so the render views are rebuilt
      // every frame now rather than only at load.
      // The pose walk is FUN_00225C90, which FUN_002261E0 calls once per live
      // slot -- not FUN_00239CE0, as this note used to say. The conclusion for
      // the two menu handlers stands, because neither calls FUN_002261E0: the
      // ninety frames of stepped hardware that came back byte-identical had
      // the lead's idle loop stopped too. Mode 3 calls it, and on hardware
      // Orphen breathes on the Equip screen. The publish below it is
      // FUN_0020C5A8, which every handler calls.
      if (!uiFrame || equipFrame || saveFieldTail || pauseFieldTail)
      {
        advanceEntityAnimations(frameTicks);
      }
      publishSceneObjectViews(frameTicks);

      const auto &leadState = leadPlayer_.viewState();
      orphen::ported::camera::FieldCameraInput cameraInput;
      cameraInput.rawHeldPad = input.rawHeldPad;
      cameraInput.rawPressedPad = input.rawPressedPad;
      cameraInput.stickAngle = input.stickAngle;
      cameraInput.stickMagnitude = input.stickMagnitude;
      cameraInput.previousStickMagnitude = previousStickMagnitude_;
      cameraInput.autoFocusGoalYaw = leadState.facingRadians;
      previousStickMagnitude_ = input.stickMagnitude;

      if (!uiFrame && !cutsceneFrame)
      {
        fieldCamera_.FUN_00216aa0_update(frameTicks, cameraInput, leadState.position, cameraGroundSampler());
      }

      // FUN_002239C8:166, `FUN_002255B8()` -- **after FUN_00216AA0**, so it
      // reads this frame's camera yaw.
      //
      // FUN_002255B8 is three lines and it is what turns the title logo. The
      // entity a scene module builds at 0x0058C7E8 -- pool slot 5 -- gets its
      // facing rewritten from the camera every frame, by type:
      //
      //   0x49  the battle logo (opcode 0xDF): dragged six units down the
      //         view forward and turned to the camera's yaw, pitch and roll.
      //         See original_battle_logo.h.
      //   0x48  facing = wrap(camera yaw + pi), DAT_00352420 being that pi.
      //
      // Nothing else writes slot 5's +0x5C: the type's own actor handler is
      // FUN_00239E78, the no-op. Verified on hardware by poking a sentinel
      // into 0x0058C844 and stepping one frame -- it came back as the camera's
      // angle again, and two screenshots 300 frames apart put the logo on
      // identical pixels while the room turned behind it.
      if (!uiFrame &&
          entityPool_.status(orphen::ported::scene::kLogoSlot) !=
              orphen::ported::entity::SlotStatus::Free &&
          entityPool_.slot(orphen::ported::scene::kLogoSlot).typeId00 ==
              orphen::ported::entity::kBattleLogoTypeId)
      {
        // DAT_0058bea0 is FUN_00216aa0:436-447's normalise(lookAt - (eye +
        // 0.4 up)), which publishOrientation keeps as the pose's forward. The
        // plain lookAt - eye put the logo 0.48 units above where PCSX2 has it.
        const auto &eye = fieldCamera_.DAT_0058c0a8_eye();
        const auto &forward = fieldCamera_.pose().forward;
        orphen::ported::entity::FUN_002255b8_place_battle_logo(
            entityPool_.slot(orphen::ported::entity::kBattleLogoSlot), eye.x, eye.y, eye.z, forward.x, forward.y,
            forward.z, fieldCamera_.yawRadians(), fieldCamera_.pitchRadians(), fieldCamera_.uGpffffb6dc_roll());
      }
      else if (!uiFrame &&
               entityPool_.status(orphen::ported::scene::kLogoSlot) !=
                   orphen::ported::entity::SlotStatus::Free &&
               entityPool_.slot(orphen::ported::scene::kLogoSlot).typeId00 ==
                   orphen::ported::scene::kLogoTypeId)
      {
        entityPool_.slot(orphen::ported::scene::kLogoSlot).facingRadians5c =
            orphen::ported::model::FUN_00216690_wrap_angle(
                fieldCamera_.yawRadians() + orphen::ported::scene::kFacingBias);
      }

      mapViewer_.setLeadPlayerView(leadState);
      mapViewer_.setFollowCameraPose(fieldCamera_.pose());
      updateMapVisibility(*loadedMap, leadState, frameTicks);
    }
    else
    {
      mapViewer_.setLeadPlayerView(std::nullopt);
      mapViewer_.setMapDrawList({});
    }
    reportLeadPlayerGroundChange();

    // FUN_00237fc0, which mode 6 runs after the actors. Cross is raw pad 0x40,
    // the same bit the interaction probe reads.
    if (!uiFrame)
    {
      itemWindow_.FUN_00237fc0_update(frameTicks, (input.rawPressedPad & 0x0040) != 0);
    }
    // The same call, for the cutscene subtitles: this is where FUN_00237fc0
    // sits in FUN_002239c8's frame, after the script has had its turn, so a
    // record opened this frame types its first character this frame.
    //
    // iGpffffb0e4 is a live global read inside FUN_00238a08, and the walk is
    // downstream of FUN_0025cfb8 in the original's frame, so the mode published
    // here is this frame's -- a line typed on the frame the bars are armed is
    // already clear of them.
    dialogueStream_.setMovieMode(DAT_00355054_letterbox_.DAT_00355054_mode());
    // A record sitting on a control-code 0x15 choice reads the pad here, and
    // writes its answer into the script work array when Cross closes it.
    orphen::ported::text::DialogueWindow::PadState dialoguePad;
    dialoguePad.uGpffffb684_held = input.rawHeldPad;
    dialoguePad.uGpffffb686_pressed = input.rawPressedPad;
    dialoguePad.uGpffffb68e_stickDirection = input.rawStickDirection;
    if (!uiFrame)
    {
      dialogueStream_.FUN_00237fc0_update(frameTicks, dialoguePad, sceneScript_.state());
      // A later page's 0x18, started by the walk rather than by the record
      // opening.
      for (const auto &started : dialogueStream_.takeStartedVoices())
      {
        std::cout << "[dialogue] next page  (voice " << started.voiceId << ", "
                  << started.holdFrames << "f)\n";
        if (voiceAudioEnabled_ && started.voiceId != 0 && voiceIndex_.hasAudio())
        {
          const std::vector<std::uint8_t> adpcm = voiceIndex_.readClipAdpcm(started.voiceId);
          if (!adpcm.empty())
          {
            soundEngine_.FUN_00207010_play_voice_line(
                orphen::ported::sound::decodePsAdpcm(adpcm).samples,
                static_cast<float>(orphen::ported::sound::kVoiceSampleRate));
          }
        }
      }
    }
    // --glyph-report. Two numbers that separate a dialogue bug from a renderer
    // one: what is in the 300 glyph slots, read back as text, and what the last
    // draw pass actually submitted. If the text is right and the submitted
    // count matches the sprite count, the letters reached the framebuffer and
    // whatever is hiding them is downstream of this file.
    if (printGlyphReport_)
    {
      const std::string screenText = dialogueStream_.window().debugScreenText();
      const auto &tally = mapViewer_.dialogueDrawTally();
      const bool skipped = tally.noSlotTexture != 0 || tally.emptyTexture != 0 ||
                           tally.noBankTexture != 0 || tally.degenerate != 0;
      if (screenText != lastGlyphScreenText_ || skipped)
      {
        lastGlyphScreenText_ = screenText;
        std::cout << "[glyphs] f=" << frameCount_ << " slots=\"" << screenText << "\"";
        std::cout << "  slots=" << dialogueStream_.window().activeSlotCount()
                  << " sprites=" << lastDialogueSpriteCount_ << " drawn=" << tally.submitted;
        if (skipped)
        {
          std::cout << "  SKIPPED noSlotTexture=" << tally.noSlotTexture
                    << " emptyTexture=" << tally.emptyTexture
                    << " noBankTexture=" << tally.noBankTexture
                    << " degenerate=" << tally.degenerate;
        }
        std::cout << '\n';
      }
    }
    {
      auto builtSprites = buildDialogueSprites();
      // FUN_00272100's "Press START button". It is a FUN_00239020 entry like
      // every glyph in the list, so it rides the same pass -- and unlike the
      // glyphs it needs no font, which is why it is appended here rather than
      // inside buildDialogueSprites (that returns early without a measured
      // font).
      if (titlePromptVisible_)
      {
        builtSprites.push_back(orphen::ported::scene::FUN_00272100_prompt_sprite());
      }
      lastDialogueSpriteCount_ = builtSprites.size();
      mapViewer_.setDialogueSprites(std::move(builtSprites));
    }
    // FUN_00233818's pentagon. Its captions ride the dialogue list, which is
    // the same FUN_00239020 path they take in the original.
    // FUN_00230E50's, on the Equip screen: the same FUN_0022EC30.
    {
      auto hudQuads = battleParty_.targetDisplayQuads();
      const auto equipQuads = buildEquipPentagonQuads();
      hudQuads.insert(hudQuads.end(), equipQuads.begin(), equipQuads.end());
      mapViewer_.setHudQuads(std::move(hudQuads));
    }

    // FUN_00267a80 measures against DAT_0058C0A8 and uGpffffb6d4 -- the camera,
    // not the player. Published after the camera has run for the frame.
    //
    // DAT_0058C0A8 is not a standalone global: it is **pool slot 1's +0x20**,
    // the camera entity FUN_00228e28 builds at boot. Writing the eye there is
    // what lets a script cue aimed at selector 1 play at the listener -- the
    // engine's "not positional" idiom, which s01_e012 uses for the storm's
    // thunder and Volcan's sword.
    publishCameraEntity();

    soundEngine_.setListener({fieldCamera_.pose().eye.x, fieldCamera_.pose().eye.y,
                              fieldCamera_.pose().eye.z, fieldCamera_.yawRadians()});

    // FUN_002000c0:214, which runs the smear once per frame between the world
    // and the bars. The step is here rather than in render() because it owns
    // the ramp in DAT_00354B88; render() takes the quad it produced.
    if (const std::optional<int> feedbackAlpha = DAT_00343878_frameFeedback_.FUN_00201a38_step();
        feedbackAlpha.has_value())
    {
      mapViewer_.setFrameFeedbackQuad(orphen::ported::render::FUN_00201a38_build_quad(
          DAT_00343878_frameFeedback_, *feedbackAlpha));
    }
    else
    {
      mapViewer_.setFrameFeedbackQuad(std::nullopt);
    }
    // FUN_002000c0:216-219: the lens flare, whenever 0x99 has given the scene a
    // sun and the area map is not up. The projection is this frame's camera,
    // which updateMapVisibility has already built, and the brightness comes
    // from the picture render() last finished -- the console reads the field
    // on screen, which is the same frame.
    if (sceneScript_.state().DAT_00343a08_sunOffset[2] != orphen::ported::render::kLensFlareOff &&
        DAT_00354d2c_gameMode_ != static_cast<std::uint32_t>(orphen::ported::scene::kAreaMapMode))
    {
      const auto &lead = entityPool_.leadPlayer();
      const float *offset = sceneScript_.state().DAT_00343a08_sunOffset;
      const orphen::ported::psm2::Vec3 sunWorld{lead.positionX20 + offset[0],
                                                lead.positionZ24 + offset[1],
                                                lead.positionY28 + offset[2]};
      std::optional<orphen::ported::render::LensFlareProjection> sunProjection;
      orphen::ported::entity::ActorEnvironment::ProjectedPoint projected;
      if (FUN_0020b600_project(sunWorld, projected))
      {
        sunProjection = orphen::ported::render::LensFlareProjection{projected.gsX, projected.gsY,
                                                                    projected.gsZ};
      }
      mapViewer_.setLensFlare(DAT_00354b90_lensFlare_.FUN_002025e0_step(
          mapViewer_.lensFlareSample(), sunProjection));
      mapViewer_.setLensFlareSampleRect(DAT_00354b90_lensFlare_.FUN_002025e0_sampleRect());
    }
    else
    {
      mapViewer_.setLensFlare({});
      mapViewer_.setLensFlareSampleRect(std::nullopt);
    }

    // FUN_002000c0's FUN_002020A8 calls, behind the same mode test.
    mapViewer_.setDepthBlurLevel(
        DAT_00354d2c_gameMode_ != static_cast<std::uint32_t>(orphen::ported::scene::kAreaMapMode)
            ? static_cast<int>(static_cast<std::int8_t>(DAT_00355657_blurLevel_))
            : 0);

    // FUN_002000c0:224-226, in the same not-the-area-map block as the smear.
    // The scroll advances here, once per step, for the reason the smear's
    // ramp does.
    if (DAT_00356100_screenLayers_.liveCount() != 0 &&
        DAT_00354d2c_gameMode_ != static_cast<std::uint32_t>(orphen::ported::scene::kAreaMapMode))
    {
      mapViewer_.setScreenLayerQuads(DAT_00356100_screenLayers_.FUN_00202ff8_step());
    }
    else
    {
      mapViewer_.setScreenLayerQuads({});
    }

    // FUN_00255CE8 emits one quad into this frame's packet list -- the game
    // over's state 0x1B, chest states 0x0D..0x13 and the equip screen each
    // call it every frame they want it -- so the alpha is spent here and
    // cleared: the quad stops the frame its caller does.
    mapViewer_.setWorldUnderlayAlpha(DAT_00255ce8_underlayAlpha_);
    DAT_00255ce8_underlayAlpha_ = 0;
    const auto veil = orphen::ported::entity::DAT_0058bb00_summonStage().takeVeil();
    mapViewer_.setSummonVeil(veil.rgb, veil.alpha);

    mapViewer_.setScreenFadeOverlay(DAT_00571dc0_screenFade_.overlay().colour,
                                    DAT_00571dc0_screenFade_.overlay().alpha);
    mapViewer_.setLetterboxBarHeight(DAT_00355054_letterbox_.barHeight());
    updateOriginalDebugOverlay();

    memory_.write(kHarnessFrameCounterAddress, frameCount_);

    return true;
  }

  // FUN_00208ee8 then FUN_00208f28: build the camera matrices, then walk the
  // map deciding what is visible, what fades and in what order it draws. This
  // runs on the simulation step rather than in render() because the fade byte
  // is per-frame state -- the original's 0x80-record +0x2E -- and stepping it
  // at the render rate would make it frame-rate dependent.
  void PortRuntime::updateMapVisibility(orphen::ported::psm2::Psm2RuntimeState &map,
                                        const PlayerViewState &leadState,
                                        std::uint32_t frameTicks)
  {
    // FUN_00208EE8's fork: mode 12 runs FUN_00214300 where every other mode
    // runs FUN_0020BEC8, and everything downstream -- the visibility walk, the
    // sort keys, the entity draw -- is handed that matrix without knowing the
    // difference. The camera was built in the frame's controller slot, so this
    // only has to pick it up.
    if (areaMapCamera_.has_value())
    {
      renderCamera_ = *areaMapCamera_;
      renderCameraYaw_ = areaMap_.DAT_00355a58_yaw();

      orphen::ported::render::MapVisibilityInput mapVisibility;
      mapVisibility.DAT_0058bed0_playerPosition = leadState.position;
      mapVisibility.DAT_0058bf08_playerHeadOffset = leadState.bodyHeight;
      // FUN_00213EF0:44 put DAT_00355628 to 500.0 for the duration, which is
      // what lets the whole level into the frustum at once.
      mapVisibility.drawDistance = mapViewer_.drawDistance();
      mapVisibility.globalFadeCap = DAT_00355700_globalFadeCap_;
      const int mapWidth = mapViewer_.lastFramebufferWidth();
      const int mapHeight = mapViewer_.lastFramebufferHeight();
      if (mapWidth > 0 && mapHeight > 0)
      {
        const auto mapCamera = orphen::ported::render::glCameraFor(
            renderCamera_, mapWidth, mapHeight,
            orphen::ported::render::constants::kGeometryNearClip, mapVisibility.drawDistance);
        mapVisibility.horizontalCullHalfTangent = std::max(1.0f, mapCamera.horizontalHalfTangent);
        mapVisibility.verticalCullHalfTangent = std::max(1.0f, mapCamera.verticalHalfTangent);
      }

      mapViewer_.setRenderCamera(renderCamera_);
      mapViewer_.setShineSource(sceneScript_.state().cGpffffb6f0_shineSource);
      // Not the orbit's angles. FUN_00200E38 reads DAT_0058bea0 every frame
      // in every mode, and nothing mode 12 runs writes it: its only writers
      // are FUN_00216AA0, FUN_00217A70, FUN_00218270, FUN_002184E8 and
      // FUN_00218710, none reachable from FUN_00224418, and FUN_00213EF0
      // neither saves nor sets it. So the highlight keeps the field camera's
      // view from the frame the map opened -- which is what the pose holds,
      // since the field camera is not stepped on a UI frame.
      mapViewer_.setGleamDirection(fieldCamera_.pose().forward);
      mapViewer_.setMapDrawList(orphen::ported::render::FUN_00209140_buildDrawList(
          map, renderCamera_, mapVisibility, &visibilityReport_));
      return;
    }

    orphen::ported::render::FieldCameraView cameraView;
    cameraView.eye = fieldCamera_.pose().eye;
    DAT_0058be80_drawnEye_ = cameraView.eye;
    cameraView.yawRadians = fieldCamera_.yawRadians();
    cameraView.pitchRadians = fieldCamera_.pitchRadians();
    // uGpffffb6dc / fGpffffb6e8. Both stand at their defaults until a camera
    // path moves them, which for this scene is the chest's contents swing.
    cameraView.rollRadians = fieldCamera_.uGpffffb6dc_roll();
    cameraView.zoomLog2 = fieldCamera_.fGpffffb6e8_zoomLog2();
    // FUN_0020bec8 spends the shake as a side effect of building the view, so
    // this has to stay on the simulation step -- one build a frame, like the
    // original -- rather than moving to render().
    cameraView.shake = &DAT_00355664_cameraShake_;
    cameraView.DAT_003555bc_frameTicks = frameTicks;
    renderCamera_ = orphen::ported::render::FUN_0020bec8_build(cameraView);
    renderCameraYaw_ = cameraView.yawRadians;

    orphen::ported::render::MapVisibilityInput visibilityInput;
    visibilityInput.DAT_0058bed0_playerPosition = leadState.position;
    visibilityInput.DAT_0058bf08_playerHeadOffset = leadState.bodyHeight;
    visibilityInput.drawDistance = mapViewer_.drawDistance();
    visibilityInput.globalFadeCap = DAT_00355700_globalFadeCap_;

    // The original culls at a fixed 90 degrees, wider than the 67.4 it draws.
    // A window wider than about 17:9 needs more than that, so widen rather
    // than pop geometry out at the edges. Headless runs have no framebuffer
    // yet and stay on the original's value, which keeps --frames deterministic.
    const int width = mapViewer_.lastFramebufferWidth();
    const int height = mapViewer_.lastFramebufferHeight();
    if (width > 0 && height > 0)
    {
      const auto camera = orphen::ported::render::glCameraFor(
          renderCamera_, width, height, orphen::ported::render::constants::kGeometryNearClip,
          visibilityInput.drawDistance);
      visibilityInput.horizontalCullHalfTangent = std::max(1.0f, camera.horizontalHalfTangent);
      visibilityInput.verticalCullHalfTangent = std::max(1.0f, camera.verticalHalfTangent);
    }

    mapViewer_.setRenderCamera(renderCamera_);
    mapViewer_.setShineSource(sceneScript_.state().cGpffffb6f0_shineSource);
    // VU1 mem[0x18]: the specular half-vector. It depends on where the camera
    // is looking, so FUN_00200e38 rebuilds it every frame and so does this.
    // DAT_0058bea0 itself, not a rebuild from yaw and pitch: the pitch is
    // eased toward the view while DAT_0058bea0 is not, so the two part
    // whenever the camera moves.
    mapViewer_.setGleamDirection(fieldCamera_.pose().forward);
    mapViewer_.setMapDrawList(orphen::ported::render::FUN_00209140_buildDrawList(
        map, renderCamera_, visibilityInput, &visibilityReport_));
  }

  void PortRuntime::render(int framebufferWidth, int framebufferHeight) const
  {
    mapViewer_.render(framebufferWidth, framebufferHeight);
  }

  // FUN_0022a418:204, `DAT_0058beb4 = DAT_0058beb4 & 0xffe7 | 0x3000`.
  // DAT_0058BEB4 is pool slot 0's +0x04, and 0x1000 of what it sets is the bit
  // FUN_00256ff8 tests before it will play a footstep -- the party members'
  // +0x04 never gets it, which is why only the lead player is audible. Type 1's
  // descriptor supplies the low bits (0x0024), so this lands on the 0x3024 the
  // s01_e024 dump holds.
  //
  // Called after every placement rather than once, because the port re-runs
  // resetToMap as the spawn is narrowed down and each of those clears the slot.
  void PortRuntime::FUN_0022a418_stamp_lead_player_flags()
  {
    auto &lead = entityPool_.leadPlayer();
    std::uint16_t base = lead.halfword04;
    if (const auto descriptor =
            descriptorTable_.FUN_00229980_resolve(static_cast<std::uint32_t>(lead.typeId00));
        descriptor.has_value())
    {
      base = descriptor->halfword0x18;
      // FUN_0022a418:201 is FUN_00229c40 on slot 0, which copies descriptor
      // +0x04 into +0x02 (type 1: 0x0001, as a hardware dump of s14_e002
      // reads). OriginalPlayerController::resetAt builds the lead from
      // struct defaults and left it 0, which every hit test's candidate mask
      // rejects: nothing outside a battle retype could hit the player.
      lead.descriptorFlags02 = descriptor->flags0x04;
      // The same FUN_00229c40 seeds +0x08 from descriptor +0x16 and ORs 0x20 in
      // for any type below 0x272. Every field dump of the lead reads 0x26; the
      // port's read 0. Bit 0x20 is FUN_002262c0:112's "push me out when a
      // collision group moves" gate, which is how hardware ejects the lead from
      // s05_e013's cage during the chest's exit fade rather than on the next
      // 64th frame. ORed rather than assigned because this re-runs after every
      // placement, and FUN_00229c40's 0x10 (snap the first pose) is left out:
      // it is consumed on the first frame and no field dump carries it.
      lead.halfword08 = static_cast<std::uint16_t>(lead.halfword08 | descriptor->halfword0x16 | 0x20u);
    }
    // FUN_00229c40's status byte for a positive type. The port had slot 0 Free,
    // which candidateAccepted also refuses. The pool walks that tick actors
    // start at slot 1 or 2, so this only lets in the walks that include slot 0
    // in the original -- the hit tests, FUN_002de5b8's freeze, the tag search.
    entityPool_.setStatus(0, orphen::ported::entity::SlotStatus::ScriptSpawned);
    lead.halfword04 = static_cast<std::uint16_t>((base & 0xFFE7u) | 0x3000u);

    // FUN_0022a418:387. The lead alone gets the bone-by-bone shadow in the field;
    // everyone else's +0x08 holds only the descriptor's 2, the plain one.
    lead.halfword08 = static_cast<std::uint16_t>(lead.halfword08 | 4u);

    // FUN_0022a418:205, `DAT_0058bf24 = 0x8000000` -- the lead's +0x74 reject
    // mask, assigned outright (FUN_00229c40's 0x04000000 does not survive).
    // 0x08000000 is the class s03_e001's pool floor carries (0x08800000), so
    // the floor is not ground for the lead, and FUN_002262c0's +0x7C gate
    // refuses a step whose corners find nothing: you cannot walk off the
    // causeway. A hardware dump there reads 0x08020000; the port lead had
    // 0x00020000 and walked straight down into the pool.
    lead.rejectTerrainMask74 = 0x08000000u;
  }

  void PortRuntime::resetLeadPlayerForLoadedMap()
  {
    const auto *loadedMap = mapViewer_.loadedMap();
    trackedMapGeneration_ = mapViewer_.loadedMapGeneration();
    reportedGroundPrimitive_.reset();
    if (loadedMap == nullptr)
    {
      mapViewer_.setLeadPlayerView(std::nullopt);
      return;
    }

    // FUN_0022A418:189-201. Slot 0's type outlives the load -- only an empty one
    // becomes Orphen, and only flag 0x500 (a new game) forces him -- so whoever
    // was leading walks out of the door. The slot is then built from that
    // type's descriptor. Scenes that want Orphen back test register 0 for 5, 6
    // or 7 on arrival and swap him in themselves (s08_e018, s11_e011).
    const std::int16_t carriedLeader =
        entityPool_.leadPlayer().typeId00 > 0 ? entityPool_.leadPlayer().typeId00 : std::int16_t{1};
    entityPool_.reset();
    entityPool_.FUN_00229c40_initialize(0, carriedLeader, descriptorTable_);
    // FUN_002d3290. Clearing the pool also drops DAT_00355e0c, so nothing from
    // the previous map keeps stepping.
    DAT_00355620_particles_.FUN_002d3290_reset([this] { return FUN_00216868_random(); });
    DAT_00355a9c_dust_.FUN_0021a698_reset();
    // FUN_0022F020:75, the one `uGpffffacec = 0` in the executable: the smoke
    // count is cleared with the rest of the map's effect state, so a cloud does
    // not follow the player into the next scene.
    DAT_0054f080_smoke_.FUN_0022f020_clear();
    DAT_00355b58_spray_.FUN_0021e540_reset();
    DAT_00355b50_haze_.FUN_0021be58_reset();
    // FUN_0021AD00. The pool is carved once at boot in the original, but its
    // gate and its live count are scene state, so the port clears it with the
    // rest -- a scene that does not arm the rain must not inherit the last
    // one's.
    DAT_00355ac0_rain_.FUN_0021ad00_reset();
    // FUN_0021B5B8, the next carve in FUN_00219258, for the same reason.
    DAT_00355ae0_snow_.FUN_0021b5b8_reset();
    DAT_00355b60_fountain_.FUN_0021f108_reset();
    // FUN_0021FA88. Carved once at boot in the original, but the gate, both
    // counts and every record are scene state, so a scene that does not arm a
    // plume must not inherit the last one's.
    DAT_00355b6c_plumes_.FUN_0021fa88_reset();
    // FUN_0023F288, the battle module's own per-scene clear.
    DAT_00573a30_swarmDust_.FUN_00288330_reset();
    DAT_00355d94_swarmWake_.FUN_002866f0_reset();
    DAT_00355de0_quarisAura_.reset();
    DAT_00355b80_gather_.reset();
    // FUN_0022a418:377-383, immediately after that same FUN_002d3290: the two
    // type 0x68 health bars, pool slots 2 and 3. Built on every scene load, not
    // only a battle one -- FUN_002d5630 is what refuses to raise one outside a
    // section-14 scene.
    orphen::ported::entity::FUN_0022a418_build_health_bars(entityPool_, descriptorTable_);
    orphen::ported::entity::FUN_0022a418_build_trap_icon(entityPool_, descriptorTable_);
    uGpffffb01c_trapHolding_ = 0;
    // FUN_0022a418:388-390, six lines further down: the type 0x58 field HP
    // gauge, pool slot 8. Skipped in a battle section, in the title stage and
    // in the arena mode the port never reaches -- see original_field_hp_gauge.h.
    orphen::ported::entity::FUN_0022a418_build_field_hp_gauge(
        entityPool_, descriptorTable_, DAT_003555d3_groupEScene_, false,
        DAT_003551f4_sceneSection_);
    // FUN_002205d0 runs once at boot rather than per scene, but every entry it
    // leaves behind is dead and every group empty, so re-running it here is the
    // same state and it stops a burst surviving a map change.
    DAT_00355b74_hitSparks_.FUN_002205d0_reset();
    DAT_004fbc7c_weaponTrails_.reset();
    pendingTrailRibbons_.clear();
    for (auto &filter : DAT_003ffe00_poseFilters_)
    {
      filter.reset();
    }
    for (auto &overrides : DAT_004a7e00_boneOverrides_)
    {
      overrides.reset();
    }
    // A stale palette would put an attachment on the previous scene's bone
    // positions for one frame. The original's bank survives a map load, but the
    // original also rebuilds every entity that has one before anything reads it;
    // the port drops them so an unrebuilt slot reads as "no palette" instead.
    for (auto &palette : DAT_00357e00_bonePalettes_)
    {
      palette.clear();
    }
    mapViewer_.setSceneObjectViews({});
    leadPlayer_.bindEntity(entityPool_.leadPlayer());
    leadPlayer_.bindEntityPool(entityPool_, 0);
    leadPlayer_.resetToMap(*loadedMap, spawnOverride_);
    FUN_0022a418_stamp_lead_player_flags();
    FUN_0022a418_reset_lead_trail();

    previousStickMagnitude_ = 0.0f;
    // A map load cannot leave a cutscene half-run behind it. FUN_0022a418:293
    // clears the fade cap for the same reason.
    DAT_00354d2c_gameMode_ = orphen::ported::player::kGameModeField;
    DAT_00355700_globalFadeCap_ = 0;
    DAT_00255ce8_underlayAlpha_ = 0;
    gameOverHandedOff_ = false;
    itemSceneRenderState_ = false;
    DAT_00571dc0_screenFade_.clearOverlay();
    // FUN_0022a418:294 clears both smear alphas on a scene load.
    DAT_00343878_frameFeedback_.reset();
    mapViewer_.setFrameFeedbackQuad(std::nullopt);
    // FUN_00271220 / FUN_0022b300 / FUN_00225340 all clear DAT_00355054 on a
    // scene change, so the bars never survive one.
    DAT_00355054_letterbox_.reset();
    mapViewer_.setLetterboxBarHeight(0);
    dialogueStream_.setMovieMode(0);
    fieldCamera_.FUN_00216930_install_normal_field_defaults();
    fieldCamera_.FUN_0022a418_reset_for_scene(entityPool_.leadPlayer().facingRadians5c,
                                              leadPlayer_.viewState().position);
    mapViewer_.setLeadPlayerView(leadPlayer_.viewState());
    mapViewer_.setFollowCameraPose(fieldCamera_.pose());
  }

  void PortRuntime::reportLeadPlayerGroundChange()
  {
    const auto &leadState = leadPlayer_.viewState();
    if (!leadState.groundHit.has_value())
    {
      if (reportedGroundPrimitive_.has_value())
      {
        std::cout << "[player] ground=none\n";
        reportedGroundPrimitive_.reset();
      }
      return;
    }

    const auto &groundHit = *leadState.groundHit;
    if (reportedGroundPrimitive_ == groundHit.primitiveIndex)
    {
      return;
    }

    reportedGroundPrimitive_ = groundHit.primitiveIndex;
    std::cout << "[player] primitive=" << groundHit.primitiveIndex
              << " triangle=" << groundHit.triangleIndex
              << " z=" << groundHit.height
              << " leading=0x" << std::hex << groundHit.leadingWord
              << " terrain=0x" << groundHit.terrainFlags << std::dec
              << (groundHit.sampledByOriginalTerrain ? " sampled" : " unsampled") << '\n';
  }

  // The half of FUN_00251ed8's state-table dispatch the player controller does
  // not own. Installed on the controller, so it runs in the same place the
  // table entry would.
  bool PortRuntime::stepScriptedPlayerState(std::uint32_t frameTicks)
  {
    auto &lead = entityPool_.leadPlayer();
    if (!orphen::ported::player::isChestCutsceneState(lead.state60))
    {
      return false;
    }

    orphen::ported::player::ChestCutsceneContext context;
    context.pool = &entityPool_;
    context.player = &lead;
    context.fade = &DAT_00571dc0_screenFade_;
    context.camera = &fieldCamera_;
    context.DAT_00354d2c_gameMode = &DAT_00354d2c_gameMode_;
    context.DAT_00355700_globalFadeCap = &DAT_00355700_globalFadeCap_;
    context.snapshot = &chestSnapshot_;
    context.setItemSceneRenderState = [this](bool enable) { setItemSceneRenderState(enable); };
    context.FUN_00255ce8_black_quad = [this](std::uint8_t alpha) { DAT_00255ce8_underlayAlpha_ = alpha; };
    context.DAT_003437b8_itemCounts = sceneScript_.state().DAT_003437b8_itemCounts;
    context.buildItemEntity = [this](std::size_t chestSlot, std::int16_t itemId) {
      return buildChestItemEntity(chestSlot, itemId);
    };
    context.openItemWindow = [this](std::size_t messageIndex, std::int32_t itemId) {
      itemWindow_.FUN_00237b38_open(messageIndex, itemId, itemDatabase_);
      std::cout << "[chest] message " << messageIndex << " \"" << itemWindow_.text() << "\"";
      if (itemId >= 0 && itemId < 0x100)
      {
        std::cout << ", item 0x" << std::hex << itemId << std::dec << " now held "
                  << static_cast<int>(sceneScript_.state().DAT_003437b8_itemCounts[itemId]);
      }
      std::cout << '\n';
      if (itemWindow_.unhandledCode() != 0)
      {
        std::cout << "[chest] message stream stopped on control code 0x" << std::hex
                  << static_cast<int>(itemWindow_.unhandledCode()) << std::dec << '\n';
      }
    };
    context.itemWindowOpen = [this] { return itemWindow_.FUN_00237c60_isOpen(); };
    context.FUN_00267d38_playSound =
        [this](std::uint16_t cue, const orphen::ported::entity::OriginalEntity &at)
    { soundEngine_.FUN_00267d38_play_at(cue, at.positionX20, at.positionZ24, at.positionY28); };
    context.frameTicks = frameTicks;
    context.FUN_002663a0_setEventFlag = [this](std::uint32_t flagId) {
      sceneScript_.state().FUN_002663a0_setEventFlag(flagId);
      std::cout << "[chest] event flag 0x" << std::hex << flagId << std::dec << " set\n";
    };

    const auto *loadedMap = mapViewer_.loadedMap();
    if (loadedMap != nullptr)
    {
      context.FUN_00227798_groundHeight =
          [loadedMap](float x, float y, float z) -> std::optional<float> {
        const auto hit = queryPsm2GroundAt(*loadedMap, x, y, z);
        if (!hit.has_value())
        {
          return std::nullopt;
        }
        return hit->height;
      };
    }

    const std::uint16_t before = lead.state60;
    orphen::ported::player::FUN_00251ed8_step_chest_cutscene(context);
    if (lead.state60 != before)
    {
      std::cout << "[chest] player state 0x" << std::hex << before << " -> 0x" << lead.state60
                << std::dec << " (frame " << frameCount_ << ")\n";
    }
    return true;
  }

  // FUN_002239c8 lines 140-165 followed by FUN_00268270. The original runs the
  // printf side inside the frame function and the layout side later in the
  // same frame; the port does both on the simulation step so the glyph list a
  // render sees is the one that frame produced, however many times it renders.
  // What FUN_00237fc0 would have in its glyph array this frame: the revealed
  // part of the caption on line 0 of the window FUN_00237b38 opened, and the
  // book prompt after it once the line is complete.
  //
  // The original builds this incrementally -- FUN_00238a08 appends one entry
  // per character as the stream runs and FUN_00237fc0 redraws the whole array
  // every frame -- so rebuilding it from the revealed count lands in the same
  // place for a single line, which is all a caption is.
  // FUN_0025B9E8(index) read as text. The messages the menus use are plain
  // NUL-terminated ASCII rather than the control-code stream a dialogue record
  // carries, so the whole of the read is the terminator.
  std::string PortRuntime::FUN_0025b9e8_text(std::size_t messageIndex) const
  {
    std::string out;
    for (const std::uint8_t byte : itemDatabase_.FUN_0025b9e8_message(messageIndex))
    {
      if (byte == 0)
      {
        break;
      }
      out.push_back(static_cast<char>(byte));
    }
    return out;
  }

  // FUN_00231A98:12-26. uGpffffbcc0 starts 0xFFFF and loses a bit for every
  // null entry of PTR_FUN_0031C3C0 -- all seven are filled, so none -- and then
  // bit 6 when `FUN_002298D0(DAT_0058BEB0) - 1` is below 2. FUN_002298D0 maps
  // the lead's entity type onto a party index; the port has no party table
  // behind it, so the mask is the unconditional 0xFFFF the entry-state scene
  // reads back on hardware, and the one conditional item is noted rather than
  // guessed at.
  // PTR_FUN_00318A88[0x10] and [0x11]: the prompt's step or the wait's, and
  // the FUN_0025D0E0(0x50000000, 1) dim both put ahead of FUN_00224218.
  bool PortRuntime::FUN_00224ba8_step_save_prompt(const InputSnapshot &input, std::uint32_t frameTicks)
  {
    namespace scene = orphen::ported::scene;
    auto &lead = entityPool_.leadPlayer();

    // FUN_00252D88 on the lead: state 0 / animation 1, +0x1B6 = 0, +0x1B8
    // raised to 1 if it was 0. It is what hands the pad back. cGpffffb6E1's
    // clamp is left out; nothing in the port reads it.
    const auto releaseLead = [&lead]
    {
      orphen::ported::entity::FUN_00225bf0_set_state_and_animation(lead, 0, 1);
      lead.idleTimer1b6 = 0;
      if (lead.interactParam1b8 == 0)
      {
        lead.interactParam1b8 = 1;
      }
    };

    scene::SavePromptStep step;
    const bool onArrival = savePrompt_.onArrival();
    if (savePrompt_.DAT_00354d2c_mode() != scene::kGameModeSaveWait)
    {
      auto &flags = sceneScript_.state();
      const bool openLatch = flags.FUN_00266368_eventFlag(scene::kSavePromptOpenFlag);
      if (openLatch)
      {
        flags.FUN_002663d8_clearEventFlag(scene::kSavePromptOpenFlag);
      }
      scene::FieldMenuPad pad;
      pad.uGpffffb684_held = static_cast<std::uint16_t>(input.rawHeldPad);
      pad.uGpffffb686_pressed = static_cast<std::uint16_t>(input.rawPressedPad);
      pad.uGpffffb68e_stickDirection = static_cast<std::uint16_t>(input.rawStickDirection);
      step = savePrompt_.FUN_00224ba8_prompt(openLatch, fieldMenu_, pad, frameTicks);
    }
    else
    {
      // Lead +0x0C bit 0, what 0x00224E9C tests.
      step = savePrompt_.FUN_00224e68_wait((lead.collisionFlags0c & 1u) != 0, frameTicks);
    }

    if (step.cue >= 0)
    {
      soundEngine_.FUN_00267d38_play_flat(static_cast<std::uint16_t>(step.cue));
    }
    if (onArrival && (step.closed || step.openSaveScreen))
    {
      // 0x00224DB4: No in mode 0xF fades the scene in. After a Yes the save
      // screen would; see the stand-in below.
      sceneScript_.FUN_0025d380_start_fade_in(DAT_00571dc0_screenFade_,
                                              scene::kArrivalSavePromptFadeIn);
    }
    if (step.closed)
    {
      // FUN_002241D8: mode 0 and FUN_0023BAE8's action ring. Then FUN_00252D88.
      DAT_00342a70_mappedActions_.reset();
      releaseLead();
      std::cout << "[save] prompt closed on No at frame " << frameCount_ << '\n';
    }
    if (step.extraPhysics)
    {
      leadPlayer_.FUN_002261e0_step_physics(frameTicks, mapViewer_.loadedMap());
    }
    if (step.openSaveScreen)
    {
      // FUN_00234468(1) and mode 8, the memory-card save screen. Not ported, so
      // the port backs out the way No does rather than leave the frame in a
      // mode it has no handler for. **The original does not do this.**
      std::cout << "[save] Yes: FUN_00234468(1) / mode 8, the save screen, is not ported;"
                   " returning to the field instead\n";
      DAT_00342a70_mappedActions_.reset();
      releaseLead();
    }

    // The tail. On arrival it is the held fade-out block, solid black. The frame
    // that ends it has the fade-in's own full black up, which the original draws
    // under its dim: still black, so the port's one overlay keeps it.
    const bool closing = step.closed || step.openSaveScreen;
    if (!onArrival)
    {
      DAT_00571dc0_screenFade_.FUN_0025d0e0_set_overlay(scene::kSavePromptDimColour,
                                                        scene::kSavePromptDimAlpha);
    }
    else if (!closing)
    {
      DAT_00571dc0_screenFade_.FUN_0025d238_step_fade_out(frameTicks);
    }

    if (closing)
    {
      savePrompt_.clear();
      DAT_00354d2c_gameMode_ = orphen::ported::player::kGameModeField;
      return true;
    }
    DAT_00354d2c_gameMode_ = static_cast<std::uint32_t>(savePrompt_.DAT_00354d2c_mode());
    return !onArrival;
  }

  // FUN_00224FF0, the field frame's gate: Start pauses, Up or Down opens the
  // field menu, Left the area map. See ported/scene/field_pause.h for how the
  // guards split between the three. The menu's own, in the original's order:
  //
  //   cGpffffb663  battle mode -- there is no field menu in a battle
  //   DAT_0058bf10 the lead's state, +0x60: no menu mid-action
  //   FUN_00237c60 a dialogue or item window is up
  bool PortRuntime::FUN_00224ff0_shared_guards_pass() const
  {
    namespace scene = orphen::ported::scene;
    // :11-49, in order. sGpffffb0ec and cGpffffb656, the attract demo, are not
    // modelled; nothing in the port sets either.
    if (sceneScript_.state().FUN_00266368_eventFlag(scene::kPauseBlockedEventFlag))
    {
      return false;
    }
    if (DAT_00355054_letterbox_.DAT_00355054_mode() != 0 || DAT_003551ec_sceneRequest_ != 0)
    {
      return false;
    }
    // DAT_0058C7E8, read raw: whatever stands in pool slot 5.
    if (entityPool_.slot(scene::kPauseBlockingSlot).typeId00 > 0)
    {
      return false;
    }
    if (DAT_003555d3_groupEScene_)
    {
      if (DAT_003551f8_groupEntry_ == scene::kPauseBlockedBattleEntry)
      {
        return false;
      }
    }
    else if (DAT_003551f4_sceneSection_ == scene::kPauseBlockedSectionBoot ||
             DAT_003551f4_sceneSection_ == scene::kPauseBlockedSectionTitle ||
             DAT_003551f4_sceneSection_ == scene::kPauseBlockedSectionD)
    {
      return false;
    }
    return !cGpffffb6d0_deathLatch_;
  }

  bool PortRuntime::FUN_00224ff0_pause(const InputSnapshot &input)
  {
    namespace scene = orphen::ported::scene;
    // :116-121 is Cross ending the attract demo; outside it, only Start.
    if ((input.rawPressedPad & scene::kPausePadStart) == 0)
    {
      return false;
    }
    // :122-142. A slot that is stopped or already ramping is left alone and
    // remembered as -1.
    for (std::size_t slot = 0; slot < pausedMusicFaders_.size(); ++slot)
    {
      if (!soundEngine_.slotPlaying(slot) || soundEngine_.slotRamping(slot))
      {
        pausedMusicFaders_[slot] = -1;
        continue;
      }
      pausedMusicFaders_[slot] = soundEngine_.slotFader(slot);
      soundEngine_.FUN_00206260_ramp_down_slot(slot, scene::kPauseMusicSpeed, scene::kPauseMusicFader);
    }
    // :143-148. A battle (or the debug byte, which the port never has up)
    // goes by way of mode 1 and its panel.
    DAT_00354d2c_gameMode_ = static_cast<std::uint32_t>(
        DAT_003555d3_groupEScene_ ? scene::kGameModePauseMenu : scene::kGameModePause);
    soundEngine_.FUN_00267d38_play_flat(static_cast<std::uint16_t>(scene::kPauseCue));
    std::cout << "[pause] paused at frame " << frameCount_ << (DAT_003555d3_groupEScene_ ? " (battle)" : "")
              << '\n';
    return true;
  }

  bool PortRuntime::FUN_00224ff0_unpause(std::uint16_t pressed)
  {
    namespace scene = orphen::ported::scene;
    // Square with the debug byte up would also flip bGpffffb66c; there is no
    // debug byte.
    if (!FUN_00224ff0_shared_guards_pass() || (pressed & scene::kPausePadStart) == 0)
    {
      return false;
    }
    for (std::size_t slot = 0; slot < pausedMusicFaders_.size(); ++slot)
    {
      if (pausedMusicFaders_[slot] >= 0)
      {
        soundEngine_.FUN_002063c8_ramp_up_slot(slot, scene::kPauseMusicSpeed, pausedMusicFaders_[slot]);
      }
    }
    // uGpffffaf26, the target-cycle display timer.
    battleParty_.setDAT_00354e96_displayTimer(0);
    return true;
  }

  bool PortRuntime::FUN_00224320_step_pause(const InputSnapshot &input, std::uint32_t frameTicks)
  {
    namespace scene = orphen::ported::scene;
    // :11-15. DAT_003555C7 is the debug byte, never up in the port.
    if (FUN_00224ff0_unpause(static_cast<std::uint16_t>(input.rawPressedPad)))
    {
      // FUN_002241D8: mode 0 and FUN_0023BAE8, so the Start is not left in the
      // action ring. FUN_00224218 is the caller's.
      DAT_00354d2c_gameMode_ = orphen::ported::player::kGameModeField;
      DAT_00342a70_mappedActions_.reset();
      pauseDrawn_ = false;
      battlePause_.clearDrawn();
      std::cout << "[pause] resumed at frame " << frameCount_ << '\n';
      return true;
    }
    // :16. The bars and the draw tail are the render's.
    DAT_00571dc0_screenFade_.FUN_0025d0e0_set_overlay(scene::kPauseDimColour, scene::kPauseDimAlpha);
    if (!DAT_003555d3_groupEScene_)
    {
      pauseDrawn_ = true;
    }
    else
    {
      FUN_00225340_step_battle_pause(input, frameTicks);
    }
    return false;
  }

  void PortRuntime::FUN_00224268_open_battle_pause()
  {
    // FUN_00206CE0: a spell line still speaking is cut. The original marks
    // DAT_00356788 0xFF and the IOP's key-off clears it; the port clears it at
    // once.
    if (DAT_00356788_voiceHoldTicks_ != 0)
    {
      DAT_00356788_voiceHoldTicks_ = 0;
      soundEngine_.FUN_00206a48_stop_voice_line();
    }
    battlePause_.FUN_00224268_open(DAT_003555d3_groupEScene_, DAT_003551f8_groupEntry_, false);
    DAT_00354d2c_gameMode_ = static_cast<std::uint32_t>(orphen::ported::scene::kGameModePause);
  }

  void PortRuntime::FUN_00225340_step_battle_pause(const InputSnapshot &input, std::uint32_t frameTicks)
  {
    namespace scene = orphen::ported::scene;
    scene::FieldMenuPad pad;
    pad.uGpffffb684_held = static_cast<std::uint16_t>(input.rawHeldPad);
    pad.uGpffffb686_pressed = static_cast<std::uint16_t>(input.rawPressedPad);
    pad.uGpffffb68e_stickDirection = static_cast<std::uint16_t>(input.rawStickDirection);
    const scene::BattlePauseStep step = battlePause_.FUN_00225340_step(pad, frameTicks, fieldMenu_);
    if (step.cue >= 0)
    {
      soundEngine_.FUN_00267d38_play_flat(static_cast<std::uint16_t>(step.cue));
    }

    // FUN_002241D8, which every action starts or ends with.
    const auto close = [this] {
      DAT_00354d2c_gameMode_ = orphen::ported::player::kGameModeField;
      DAT_00342a70_mappedActions_.reset();
    };
    switch (step.action)
    {
    case scene::BattlePauseStep::Action::None:
      return;
    case scene::BattlePauseStep::Action::Resume:
      // :28-35. Start forced into the pressed word, so FUN_00224FF0 takes the
      // unpause branch -- if its guards let it.
      FUN_00224ff0_unpause(scene::kPausePadStart);
      close();
      battleParty_.setDAT_00354e96_displayTimer(0);
      std::cout << "[pause] battle pause: resumed at frame " << frameCount_ << '\n';
      return;
    case scene::BattlePauseStep::Action::Close:
      close();
      DAT_00355054_letterbox_.reset();
      return;
    case scene::BattlePauseStep::Action::ChangeEquipment:
    {
      close();
      DAT_00355054_letterbox_.reset();
      // FUN_0022EAD0: the Equip screen, entered at state 1 with row 6 chosen
      // and the lead's physics off (+0x04 bit 0x100). The music stays ducked:
      // the screen leaves a battle by reloading it.
      DAT_00354d2c_gameMode_ = static_cast<std::uint32_t>(scene::kGameModeEquipScreen);
      fieldMenu_.setUGpffffae34_selected(scene::kFieldMenuEquipItem);
      auto &lead = entityPool_.leadPlayer();
      lead.halfword04 = static_cast<std::uint16_t>(lead.halfword04 | 0x100u);
      DAT_00354da0_equipState_ = scene::kEquipStateEnter;
      std::cout << "[pause] battle pause: Change Equipment at frame " << frameCount_ << '\n';
      return;
    }
    case scene::BattlePauseStep::Action::QuitToTitle:
      close();
      DAT_00355054_letterbox_.reset();
      if (step.clearReturnedFlag)
      {
        sceneScript_.state().FUN_002663d8_clearEventFlag(scene::kReturnedFromGameFlag);
      }
      // LAB_00225414. FUN_00237B38(0) points the window at no stream, which
      // is the port's close(); its event-flag writes are not modelled.
      DAT_003555d2_movieRequest_ = -1;
      itemWindow_.close();
      DAT_003551ec_sceneRequest_ = scene::kBattlePauseQuitRequest;
      DAT_003551f4_sceneSection_ = scene::kTitleSceneSection;
      DAT_003551f0_sceneEntry_ = scene::kTitleSceneEntry;
      DAT_00571dc0_screenFade_.FUN_0025d1c0_arm(true, 0x0C, 0);
      std::cout << "[pause] battle pause: quit to s12_e010 at frame " << frameCount_ << '\n';
      return;
    }
  }

  void PortRuntime::FUN_00224ff0_field_menu_gate(const InputSnapshot &input)
  {
    // 0x5000: Up or Down newly pressed, and 0x8000 Left. Not the stick --
    // FUN_00224FF0 reads uGpffffb686 straight, with none of FUN_0023B9F8's
    // folding in of uGpffffb68e, so the movement stick opens neither.
    constexpr std::uint16_t kPadUpOrDown = 0x5000;
    constexpr std::uint16_t kPadLeft = 0x8000;
    // :84, `uGpffffb686 & 0x840`: Start or Cross takes the pause branch, and
    // a Cross there does nothing -- so Up and Cross on one frame open nothing.
    constexpr std::uint16_t kPadStartOrCross = 0x0840;
    if ((input.rawPressedPad & (kPadUpOrDown | kPadLeft | kPadStartOrCross)) == 0)
    {
      return;
    }
    if (DAT_00354d2c_gameMode_ != orphen::ported::player::kGameModeField)
    {
      return;
    }
    if (!FUN_00224ff0_shared_guards_pass())
    {
      return;
    }
    if ((input.rawPressedPad & kPadStartOrCross) != 0)
    {
      FUN_00224ff0_pause(input);
      return;
    }

    // :85-95, the guards only the menu and the map have.
    if (battleParty_.battleActive(DAT_003555d3_groupEScene_) || battleParty_.battleRunning())
    {
      return;
    }
    if (entityPool_.leadPlayer().state60 != 0)
    {
      return;
    }
    if (itemWindow_.FUN_00237c60_isOpen() || dialogueStream_.FUN_00237c60_busy())
    {
      return;
    }
    if (!dialogueFont_.measured() || !itemDatabase_.loaded())
    {
      return;
    }

    // FUN_00224FF0:103-113. Every guard above is shared; only here do the two
    // parts of the gate diverge, and Left is checked second, so Up+Left on the
    // same frame opens the menu and not the map.
    if ((input.rawPressedPad & kPadUpOrDown) == 0)
    {
      // `FUN_00266368(0x512)` -- without the flag the press does nothing at
      // all, not even a refusal sound.
      if (!sceneScript_.state().FUN_00266368_eventFlag(orphen::ported::scene::kAreaMapEventFlag))
      {
        return;
      }
      FUN_00213ef0_open_area_map();
      DAT_00354d2c_gameMode_ = static_cast<std::uint32_t>(orphen::ported::scene::kAreaMapMode);
      return;
    }

    std::array<std::string, orphen::ported::scene::kFieldMenuItemCount> labels;
    for (std::size_t index = 0; index < labels.size(); ++index)
    {
      labels[index] = FUN_0025b9e8_text(
          static_cast<std::size_t>(orphen::ported::scene::kFieldMenuFirstLabelMessage) + index);
    }
    fieldMenu_.FUN_00231a98_open(labels, FUN_00231a98_availability(), dialogueFont_);
    // FUN_00237AD8 -> FUN_00267D38(4, 0), the non-positional path.
    soundEngine_.FUN_00267d38_play_flat(orphen::ported::scene::kFieldMenuCueOpen);
    DAT_00354d2c_gameMode_ = static_cast<std::uint32_t>(fieldMenu_.DAT_00354d2c_mode());
    std::cout << "[menu] opened at frame " << frameCount_ << '\n';
  }

  // FUN_002294D0, the new-game reset. Its only caller that matters is
  // FUN_0022A418:45, behind flag 0x500 (FUN_00228E28 runs it once at boot).
  //
  // Two of its writes have no port state to land in: FUN_00267E78(0x343838,
  // 0x40), a 64-byte counter table only the battle-side FUN_00245860 bumps, and
  // DAT_00355638. DAT_003555C7 is the cheat byte, 0 on retail, so the three
  // loadout bytes it would set are skipped with it.
  void PortRuntime::FUN_002294d0_new_game_reset()
  {
    auto &state = sceneScript_.state();

    // :12-28. Flags 0x50C..0x50F and the byte at DAT_00342C8F -- flag bucket
    // 0x11F -- are the only things carried across the 0x900-byte wipe.
    constexpr std::size_t kKeptBucket = 0x342c8f - 0x342b70;
    const std::uint8_t keptByte = state.DAT_00342b70_flags[kKeptBucket];
    bool keptFlags[4]{};
    for (std::uint32_t index = 0; index < 4; ++index)
    {
      keptFlags[index] = state.FUN_00266368_eventFlag(0x50C + index);
    }
    std::fill(std::begin(state.DAT_00342b70_flags), std::end(state.DAT_00342b70_flags), std::uint8_t{0});
    for (std::uint32_t index = 0; index < 4; ++index)
    {
      if (keptFlags[index])
      {
        state.FUN_002663a0_setEventFlag(0x50C + index);
      }
    }
    state.DAT_00342b70_flags[kKeptBucket] = keptByte;

    // :33-42. The seven party records, each with +0x0A (DAT_00343692 for its
    // slot) at 0x100 -- "not in the pool".
    state.FUN_002294d0_load_party_records(characterStats_);
    std::fill(std::begin(state.DAT_00343692_partySlots), std::end(state.DAT_00343692_partySlots),
              std::uint16_t{0x100});
    state.FUN_002663a0_setEventFlag(0x501);
    state.FUN_00251dc0_load_player_stats(entityPool_.leadPlayer());
    // :46. Orphen's record says pool slot 0.
    state.DAT_00343692_partySlots[0] = 0;
    // :48, FUN_00267E78(0x3437B8, 0x80): the inventory, spells included.
    std::fill_n(state.DAT_003437b8_itemCounts, 0x80, std::uint8_t{0});
    battleParty_.FUN_002294d0_new_game_reset();
    state.FUN_002663a0_setEventFlag(0x513);
    state.FUN_002663a0_setEventFlag(0x7BC);
    std::cout << "[title] FUN_002294D0: new game -- flags, party records and items reset;"
                 " flag bytes 0xA0..0xA3 = "
              << std::hex;
    for (std::size_t bucket = 0xA0; bucket < 0xA4; ++bucket)
    {
      std::cout << static_cast<int>(state.DAT_00342b70_flags[bucket]) << ' ';
    }
    std::cout << "0xF7 = " << static_cast<int>(state.DAT_00342b70_flags[0xF7]) << std::dec << '\n';
  }

  // FUN_00237A08, whole. The gp names resolve against 0x00359F70: uGpffffb280
  // and uGpffffb284 are DAT_003551F0 / DAT_003551F4, the scene entry and
  // section, uGpffffb27c is the DAT_003551EC request, and uGpffffb662 is
  // DAT_003555D2, the movie request.
  //
  // So this is a scene load of s12_e010, not a game mode -- an earlier note
  // read the 0xC as DAT_00354D2C. Request 2 holds the load behind the fade it
  // arms and carries neither spawn bit, so the title scene places its actor
  // itself. The 0xFF movie request is the point of the fifth line:
  // FUN_0022A418:58 queues movie 0x12 for any load of s12_e010 whose movie byte
  // is zero, and -1 is neither zero nor positive, so coming back to the title
  // skips the opening movie.
  void PortRuntime::FUN_00237a08_return_to_title()
  {
    DAT_00571dc0_screenFade_.FUN_0025d1c0_arm(true, 0x0C, 0);
    DAT_003551f0_sceneEntry_ = orphen::ported::scene::kTitleSceneEntry;
    DAT_003551f4_sceneSection_ = orphen::ported::scene::kTitleSceneSection;
    DAT_003551ec_sceneRequest_ = 2;
    DAT_003555d2_movieRequest_ = -1;
    // FUN_0023BB00 zeroes the four rumble channels at DAT_00571B50 and this
    // pad's motor timers. The port has no rumble.
    sceneScript_.state().FUN_002663d8_clearEventFlag(
        orphen::ported::scene::kReturnedFromGameFlag);
    // FUN_002241D8.
    DAT_00354d2c_gameMode_ = orphen::ported::player::kGameModeField;
    DAT_00342a70_mappedActions_.reset();
    std::cout << "[title] FUN_00237A08: fade out, then s12_e010 (frame " << frameCount_ << ")\n";
  }

  // FUN_00213EF0. The original pushes fifteen regions onto the scratch stack at
  // 0x01949A10 and overwrites each; this saves and overwrites the ones the
  // port has state for. One it skips is opcode 0x99's sun offset at
  // 0x00343A08, whose DAT_00343A10 goes to -1000.0 -- the literal
  // FUN_002000C0:217 reads as "skip FUN_002025E0". The port's flare step tests
  // the game mode as well, as FUN_002000C0 does, so leaving the offset alone
  // and letting the close restore nothing comes to the same thing.
  // FUN_0020b600 (0x0020b600), the VU0 transform-and-project, for the
  // behaviours that need a screen position before render() runs: FUN_002d73e8's
  // target cursor and FUN_002025E0's sun. `renderCamera_` is the same matrix
  // the sprite pass projects with, so they all agree exactly.
  bool PortRuntime::FUN_0020b600_project(
      const orphen::ported::psm2::Vec3 &world,
      orphen::ported::entity::ActorEnvironment::ProjectedPoint &out) const
  {
    const auto viewSpace = renderCamera_.toViewSpace(world);
    if (viewSpace.z <= orphen::ported::render::kDAT_0035209c_spriteNearClip)
    {
      return false;
    }
    out.gsX = static_cast<std::int32_t>(viewSpace.x * renderCamera_.projection.at(0, 0) / viewSpace.z +
                                        renderCamera_.projection.at(2, 0));
    out.gsY = static_cast<std::int32_t>(viewSpace.y * renderCamera_.projection.at(1, 1) / viewSpace.z +
                                        renderCamera_.projection.at(2, 1));
    out.viewZ = viewSpace.z;
    // FUN_0020f510's own depth key, so a screen-space sprite lands in the
    // same bucket range as a projected one.
    out.gsZ = static_cast<std::int32_t>(orphen::ported::render::kDAT_003555a4_depthNumerator / viewSpace.z +
                                        orphen::ported::render::kDAT_003555a0_depthOffset);
    return true;
  }

  void PortRuntime::FUN_00213ef0_open_area_map()
  {
    auto &lead = entityPool_.leadPlayer();

    // FUN_00213EF0:11-19, the three-word copy of slot 0's position into
    // DAT_0055F090. It runs before the respawn, so the focus is where the
    // player was standing.
    areaMap_.FUN_00213ef0_open({lead.positionX20, lead.positionZ24, lead.positionY28},
                              fieldCamera_.yawRadians());

    areaMapSaved_.DAT_0058beb0_leadPlayer = lead;
    for (std::size_t slot = 0; slot < entityPool_.slotCount(); ++slot)
    {
      areaMapSaved_.DAT_005a96b0_slotStatus[slot] = entityPool_.status(slot);
    }
    auto *lightDirection = sceneScript_.state().DAT_003439c8_vector;
    for (int axis = 0; axis < 3; ++axis)
    {
      areaMapSaved_.DAT_003439c8_lightDirection[axis] = lightDirection[axis];
    }
    auto &sceneState = sceneScript_.state();
    areaMapSaved_.DAT_00343888_lights = sceneState.DAT_00343888_lights;
    areaMapSaved_.uGpffffb6fc_globalRgb = sceneState.uGpffffb6fc_globalRgb;
    areaMapSaved_.uGpffffb700_vectorRgb = sceneState.uGpffffb700_vectorRgb;
    areaMapSaved_.uGpffffb704_color1 = sceneState.uGpffffb704_color1;
    areaMapSaved_.uGpffffb708_color2 = sceneState.uGpffffb708_color2;
    areaMapSaved_.fGpffffb70c_fadeNear = sceneState.fGpffffb70c_fadeNear;
    areaMapSaved_.fGpffffb710_fadeFar = sceneState.fGpffffb710_fadeFar;
    areaMapSaved_.DAT_00355628_drawDistance = mapViewer_.drawDistance();
    areaMapSaved_.DAT_00355700_globalFadeCap = DAT_00355700_globalFadeCap_;
    std::copy_n(DAT_003ffe00_poseFilters_[0].bones.begin(),
                areaMapSaved_.DAT_003ffe00_poseFilter.size(),
                areaMapSaved_.DAT_003ffe00_poseFilter.begin());
    areaMapSaved_.DAT_004a7e00_boneOverrides = DAT_004a7e00_boneOverrides_[0];

    // FUN_00213EF0:56-72. Slots 1..255 go dark unless they are map furniture:
    // +0x08 bit 0x2000 clear and a type at or above 0x272, with type 0x38
    // reading its real one out of +0x1CE first. Slot 0 is skipped -- the walk
    // starts at DAT_0058C088 -- because it is about to become the marker.
    std::size_t kept = 0;
    for (std::size_t slot = 1; slot < entityPool_.slotCount(); ++slot)
    {
      if (entityPool_.status(slot) == orphen::ported::entity::SlotStatus::Free)
      {
        continue;
      }
      const auto &entity = entityPool_.slot(slot);
      std::uint16_t type = static_cast<std::uint16_t>(entity.typeId00);
      if (type == orphen::ported::scene::kAreaMapIndirectType)
      {
        type = static_cast<std::uint16_t>(entity.originalType1ce);
      }
      const bool hidden =
          (entity.halfword08 & orphen::ported::scene::kAreaMapHiddenFlag08) != 0 ||
          type < orphen::ported::scene::kAreaMapKeptTypeFloor;
      if (hidden)
      {
        entityPool_.setStatus(slot, orphen::ported::entity::SlotStatus::Free);
      }
      else
      {
        ++kept;
      }
    }

    // 0x00214154-0x002141A8. Four fields are read out of the slot, the slot is
    // respawned as the marker actor -- FUN_00229C40 clears all 0x1D8 bytes of
    // it -- and then exactly those four are put back: +0x20, +0x24, +0x28 and
    // the ground height at +0x4C. **The facing is not among them.** The arrow
    // points wherever the descriptor leaves it, not where the player was
    // looking. (Ghidra's decompile of this drops +0x24 and +0x4C; the
    // disassembly has all four.)
    const float markerX = lead.positionX20;
    const float markerZ = lead.positionZ24;
    const float markerY = lead.positionY28;
    const float markerGround = lead.groundHeight4c;

    entityPool_.FUN_00229c40_initialize(0, orphen::ported::scene::kAreaMapMarkerType,
                                        descriptorTable_);
    entityPool_.setStatus(0, orphen::ported::entity::SlotStatus::ScriptSpawned);
    auto &marker = entityPool_.leadPlayer();
    marker.positionX20 = markerX;
    marker.positionZ24 = markerZ;
    marker.positionY28 = markerY;
    marker.groundHeight4c = markerGround;
    marker.halfword04 = static_cast<std::uint16_t>(
        marker.halfword04 | orphen::ported::scene::kAreaMapMarkerFlags04);
    // `sh zero, 0xa0(s0)` in the return's delay slot.
    marker.animationA0 = 0;

    // FUN_00213EF0's remaining global writes that the port has state for. The
    // colour pair going to 0 is what turns the void around the level black:
    // the port clears the game viewport to uGpffffb704 rather than leaving a
    // seam at the fog horizon.
    for (std::uint32_t light = 0; light < orphen::ported::render::LightTable::kSlotCount; ++light)
    {
      sceneState.DAT_00343888_lights.slot(light).radius = 0.0f;
    }
    sceneState.uGpffffb6fc_globalRgb = orphen::ported::scene::kAreaMapAmbientRgb;
    sceneState.uGpffffb700_vectorRgb = orphen::ported::scene::kAreaMapLightRgb;
    sceneState.uGpffffb704_color1 = 0;
    sceneState.uGpffffb708_color2 = 0;
    sceneState.fGpffffb70c_fadeNear = 500.0f;
    sceneState.fGpffffb710_fadeFar = 600.0f;
    mapViewer_.setDrawDistance(orphen::ported::scene::kDAT_00355628_areaMapDrawDistance);
    DAT_00355700_globalFadeCap_ = 0;

    std::cout << "[map] opened at frame " << frameCount_ << ", " << kept
              << " slot(s) kept visible" << '\n';
  }

  // FUN_002141D8: pop every region FUN_00213EF0 pushed, in the order it pushed
  // them. Nothing is merged back -- the map view's writes are discarded whole.
  void PortRuntime::FUN_002141d8_close_area_map()
  {
    areaMap_.FUN_002141d8_close();
    areaMapCamera_.reset();

    entityPool_.leadPlayer() = areaMapSaved_.DAT_0058beb0_leadPlayer;
    for (std::size_t slot = 0; slot < entityPool_.slotCount(); ++slot)
    {
      entityPool_.setStatus(slot, areaMapSaved_.DAT_005a96b0_slotStatus[slot]);
    }
    auto *lightDirection = sceneScript_.state().DAT_003439c8_vector;
    for (int axis = 0; axis < 3; ++axis)
    {
      lightDirection[axis] = areaMapSaved_.DAT_003439c8_lightDirection[axis];
    }
    auto &sceneState = sceneScript_.state();
    sceneState.DAT_00343888_lights = areaMapSaved_.DAT_00343888_lights;
    sceneState.uGpffffb6fc_globalRgb = areaMapSaved_.uGpffffb6fc_globalRgb;
    sceneState.uGpffffb700_vectorRgb = areaMapSaved_.uGpffffb700_vectorRgb;
    sceneState.uGpffffb704_color1 = areaMapSaved_.uGpffffb704_color1;
    sceneState.uGpffffb708_color2 = areaMapSaved_.uGpffffb708_color2;
    sceneState.fGpffffb70c_fadeNear = areaMapSaved_.fGpffffb70c_fadeNear;
    sceneState.fGpffffb710_fadeFar = areaMapSaved_.fGpffffb710_fadeFar;
    mapViewer_.setDrawDistance(areaMapSaved_.DAT_00355628_drawDistance);
    DAT_00355700_globalFadeCap_ = areaMapSaved_.DAT_00355700_globalFadeCap;
    std::copy(areaMapSaved_.DAT_003ffe00_poseFilter.begin(),
              areaMapSaved_.DAT_003ffe00_poseFilter.end(),
              DAT_003ffe00_poseFilters_[0].bones.begin());
    DAT_004a7e00_boneOverrides_[0] = areaMapSaved_.DAT_004a7e00_boneOverrides;

    std::cout << "[map] closed" << '\n';
  }

  // FUN_00214300, reached through FUN_00208EE8's `iGpffffadbc == 0xC` fork. The
  // original runs it between FUN_00208450 and FUN_00208F28; the port runs it in
  // the frame's controller slot instead, which is equivalent because nothing
  // between the two touches the pad globals or the orbit state.
  void PortRuntime::FUN_00214300_step_area_map(const InputSnapshot &input,
                                               std::uint32_t frameTicks)
  {
    orphen::ported::scene::AreaMapPad pad;
    pad.DAT_003555f4_held = input.rawHeldPad;
    pad.DAT_003555f6_pressed = input.rawPressedPad;
    pad.DAT_003555e4_moveAngle = input.stickAngle;
    pad.DAT_003555e8_moveMagnitude = input.stickMagnitude;
    pad.DAT_003555ec_cameraAngle = input.cameraStickAngle;
    pad.DAT_003555f0_cameraMagnitude = input.cameraStickMagnitude;

    const orphen::ported::scene::AreaMapStep step =
        areaMap_.FUN_00214300_step(pad, frameTicks, false);
    areaMapCamera_ = step.camera;

    // 0x0021437C-0x002143A4: the marker's +0x14C and +0x150 track 2.0 / zoom,
    // so it holds its size on screen however far the view pulls back, and
    // DAT_00355A50 puts +0xA4 to 1 on the first frame.
    auto &marker = entityPool_.leadPlayer();
    marker.scale14c = step.markerScale;
    marker.scaleZ150 = step.markerScale;
    if (step.markerStateReset)
    {
      marker.stateResetA4 = 1;
    }

    // FUN_00216510(0x3439C8): the key light, which circles the level once every
    // six seconds.
    auto *lightDirection = sceneScript_.state().DAT_003439c8_vector;
    lightDirection[0] = step.DAT_003439c8_lightDirection.x;
    lightDirection[1] = step.DAT_003439c8_lightDirection.y;
    lightDirection[2] = step.DAT_003439c8_lightDirection.z;

    // FUN_00225C90(0x58BEB0) at 0x00214374, the first thing FUN_00214300 does.
    // It is the one thing mode 12 still steps, and it steps only slot 0.
    advanceEntityAnimations(frameTicks, true);
  }

  std::vector<orphen::ported::text::DialogueSprite> PortRuntime::buildDialogueSprites() const
  {
    namespace text = orphen::ported::text;
    if (!dialogueFont_.measured())
    {
      return {};
    }

    // FUN_00231C50, which both menu modes run, or FUN_00232FA8 in its place. It
    // is the whole of what the two handlers draw beyond the world behind it, so
    // it goes in ahead of everything else the list carries. Keyed on what the
    // last step drew rather than on open(): the confirm draws on the frame it
    // closes the menu.
    //
    // The Equip screen first: FUN_0022E910's draw, which is all mode 3 puts
    // over the world.
    if (equipDrawn_)
    {
      return buildEquipScreenSprites();
    }
    if (savePrompt_.drawn())
    {
      orphen::ported::scene::SavePromptText strings;
      strings.title = FUN_0025b9e8_text(orphen::ported::scene::kSavePromptTitleMessage);
      strings.yes = FUN_0025b9e8_text(orphen::ported::scene::kSavePromptYesMessage);
      strings.no = FUN_0025b9e8_text(orphen::ported::scene::kSavePromptNoMessage);
      strings.hint = FUN_0025b9e8_text(orphen::ported::scene::kSavePromptHintMessage);
      return savePrompt_.layout(strings, dialogueFont_);
    }
    if (fieldMenu_.returnToTitleDrawn())
    {
      orphen::ported::scene::ReturnToTitleText strings;
      strings.question = FUN_0025b9e8_text(orphen::ported::scene::kReturnToTitleQuestionMessage);
      strings.caption = FUN_0025b9e8_text(orphen::ported::scene::kFieldMenuCaptionMessage);
      strings.yes = FUN_0025b9e8_text(orphen::ported::scene::kReturnToTitleYesMessage);
      strings.no = FUN_0025b9e8_text(orphen::ported::scene::kReturnToTitleNoMessage);
      return fieldMenu_.FUN_00232fa8_layout(strings, dialogueFont_);
    }
    if (fieldMenu_.panelDrawn())
    {
      return fieldMenu_.FUN_00231c50_layout(
          FUN_0025b9e8_text(orphen::ported::scene::kFieldMenuCaptionMessage), dialogueFont_);
    }

    // FUN_00224320:17-19, the whole of what mode 2 draws over the world:
    // message 0x25 centred on x 0, at y 0xB. The dialogue windows are not
    // drawn, since the handler has no FUN_00237FC0.
    // FUN_00225340's three lines, the battle pause's in place of that.
    if (battlePause_.drawn())
    {
      namespace scene = orphen::ported::scene;
      scene::BattlePauseText strings;
      strings.line0 = FUN_0025b9e8_text(static_cast<std::size_t>(battlePause_.DAT_005609c0_line0Message()));
      strings.line1 = FUN_0025b9e8_text(static_cast<std::size_t>(battlePause_.DAT_005609c2_line1Message()));
      strings.caption = FUN_0025b9e8_text(scene::kBattlePauseCaptionMessage);
      return battlePause_.layout(strings, dialogueFont_);
    }
    if (pauseDrawn_)
    {
      namespace scene = orphen::ported::scene;
      const std::string caption = FUN_0025b9e8_text(scene::kPauseCaptionMessage);
      if (caption.empty())
      {
        return {};
      }
      const int width = text::FUN_00238e68_measure(caption, dialogueFont_, scene::kPauseCaptionCellWidth);
      return text::FUN_00238608_layout(-width / 2, scene::kPauseCaptionY, caption, text::kColorDefault,
                                       scene::kPauseCaptionCellWidth, scene::kPauseCaptionCellHeight,
                                       dialogueFont_);
    }

    // FUN_00224418:19-21, the whole of what mode 12 draws over the world:
    // message 0x30, "Press <Cross> to Exit", right-aligned to entry x 0x138 at
    // y -0x60.
    if (areaMap_.open())
    {
      const std::string caption = FUN_0025b9e8_text(orphen::ported::scene::kAreaMapCaptionMessage);
      if (caption.empty())
      {
        return {};
      }
      constexpr int kAreaMapCaptionRightEdge = 0x138;
      constexpr int kAreaMapCaptionY = -0x60;
      constexpr int kAreaMapCaptionCellWidth = 0x14;
      constexpr int kAreaMapCaptionCellHeight = 0x16;
      const int width =
          text::FUN_00238e68_measure(caption, dialogueFont_, kAreaMapCaptionCellWidth);
      return text::FUN_00238608_layout(kAreaMapCaptionRightEdge - width, kAreaMapCaptionY,
                                       caption, text::kColorDefault, kAreaMapCaptionCellWidth,
                                       kAreaMapCaptionCellHeight, dialogueFont_);
    }

    // 0x002726DC-0x00272740, the island map's two lines.
    if (islandMapTextDrawn_)
    {
      namespace scene = orphen::ported::scene;
      std::vector<text::DialogueSprite> lines = text::FUN_00238608_layout(
          scene::kIslandTextRightEdge -
              text::FUN_00238e68_measure(islandMapName_, dialogueFont_, scene::kIslandNameCell),
          scene::kIslandNameY, islandMapName_, text::kColorDefault, scene::kIslandNameCell,
          scene::kIslandNameCell, dialogueFont_);
      const std::string exit = FUN_0025b9e8_text(scene::kIslandExitMessage);
      const auto second = text::FUN_00238608_layout(
          scene::kIslandTextRightEdge -
              text::FUN_00238e68_measure(exit, dialogueFont_, scene::kIslandExitCellWidth),
          scene::kIslandExitY, exit, text::kColorDefault, scene::kIslandExitCellWidth,
          scene::kIslandExitCellHeight, dialogueFont_);
      lines.insert(lines.end(), second.begin(), second.end());
      return lines;
    }

    // The cutscene subtitles. These come out of the real glyph slot array, so
    // they are already placed, paced and wrapped; nothing is rebuilt here.
    // Only one of the two windows can be up at a time -- a chest is not opened
    // mid-cutscene -- but appending rather than choosing keeps that an
    // observation about the data instead of an assumption in the code.
    std::vector<text::DialogueSprite> sprites = dialogueStream_.sprites();

    // FUN_00233818's two captions, right-aligned down the same edge. They are
    // built on the simulation step, inside FUN_0023C340, and only collected
    // here.
    const auto &target = battleParty_.targetDisplaySprites();
    sprites.insert(sprites.end(), target.begin(), target.end());

    // FUN_00237fc0:65-68, the caption a control-code 0x15 menu holds in the
    // corner while it waits: message 0x28 of SCR.BIN resource 1, which is
    // "Press <Cross> to Select", right-aligned to entry x 0x130 at y -0xA4. It
    // is rebuilt here rather than in the window because the message table
    // belongs to the item database, not to the dialogue system.
    if (dialogueStream_.choiceActive())
    {
      const std::string caption = FUN_0025b9e8_text(kChoiceCaptionMessage);
      if (!caption.empty())
      {
        const int width = text::FUN_00238e68_measure(caption, dialogueFont_, kChoiceCaptionCell);
        const std::vector<text::DialogueSprite> row =
            text::FUN_00238608_layout(kChoiceCaptionRightEdge - width, kChoiceCaptionY, caption,
                                      text::kColorDefault, kChoiceCaptionCell,
                                      kChoiceCaptionCellHeight, dialogueFont_);
        sprites.insert(sprites.end(), row.begin(), row.end());
      }
    }

    if (!itemWindow_.FUN_00237c60_isOpen())
    {
      return sprites;
    }

    // The typewriter counts characters across the whole stream, so the reveal
    // spills from one line onto the next the way FUN_00237de8 emits them.
    std::size_t remaining = itemWindow_.revealedCharacters();
    int penX = 0;
    int lastLine = 0;
    for (const auto &line : itemWindow_.lines())
    {
      if (remaining == 0)
      {
        break;
      }
      const std::size_t take = std::min(remaining, line.text.size());
      remaining -= take;
      // iGpffffbcd8 steps the row and FUN_00238f98 puts the pen back to zero.
      penX = 0;
      lastLine = line.index;
      const int originY = text::kWindowOriginY + line.index * text::kLineStep;
      const std::vector<text::DialogueSprite> row = text::FUN_00238a08_layoutLine(
          std::string_view(line.text).substr(0, take), dialogueFont_, text::kWindowOriginX,
          originY, penX);
      sprites.insert(sprites.end(), row.begin(), row.end());
    }

    if (itemWindow_.awaitingConfirm())
    {
      sprites.push_back(text::promptSprite(text::kWindowOriginX,
                                           text::kWindowOriginY + lastLine * text::kLineStep, penX,
                                           static_cast<int>(itemWindow_.promptTicks())));
    }
    return sprites;
  }

  void PortRuntime::updateOriginalDebugOverlay()
  {
    // cGpffffb66a and cGpffffb66c. Both are cheat/menu bytes in the original
    // and there is no way into either yet, so the port holds them on -- which
    // is also the state the s01_e024 EE dump was captured in. Debug active
    // plus output on is what selects the detailed readout.
    DAT_00572c38_debugText_.setDAT_003555da_debugActive(true);
    DAT_00572c38_debugText_.setDAT_003555dc_outputEnabled(true);

    if (DAT_00355098_positionDisplay_)
    {
      const auto &lead = entityPool_.leadPlayer();
      const auto &pose = fieldCamera_.pose();

      orphen::ported::debug::PositionDisplayState state;
      state.DAT_0058bed0_playerX = lead.positionX20;
      state.DAT_0058bed4_playerY = lead.positionZ24;
      state.DAT_0058bed8_playerZ = lead.positionY28;
      state.DAT_0058bebc_moveFlags = lead.collisionFlags0c;
      state.DAT_0058beb4_attrFlags = lead.halfword04;
      state.DAT_0058beb8_stateFlags = lead.halfword08;
      state.DAT_0058beb6_nowFlags = lead.flags06;
      state.DAT_0058be90_targetX = pose.target.x;
      state.DAT_0058be94_targetY = pose.target.y;
      state.DAT_0058be98_targetZ = pose.target.z;
      state.DAT_0058c0a8_cameraX = pose.eye.x;
      state.DAT_0058c0ac_cameraY = pose.eye.y;
      state.DAT_0058c0b0_cameraZ = pose.eye.z;

      // DAT_003551f4 / DAT_003551f0. The MCB selection is the same pair: the
      // dump for s01_e024 holds 1 and 0x18, and the line reads MP0124.
      if (const auto scene = mapViewer_.loadedDiscScene())
      {
        state.iGpffffb284_mapSection = scene->section;
        state.uGpffffb280_mapEntry = scene->entry;
      }

      orphen::ported::debug::FUN_002239c8_emitPositionDisplay(DAT_00572c38_debugText_, state);
    }

    mapViewer_.setOriginalDebugGlyphs(DAT_00572c38_debugText_.FUN_00268270_layoutAndDrain());

    if (waitMarkers_)
    {
      orphen::harness::MapViewer::WaitMarkers markers;
      markers.enabled = true;
      if (dialogueStream_.FUN_00237c60_busy())
      {
        markers.voice = dialogueStream_.window().diagnosticWaitingOnVoice();
        markers.holdTicks = dialogueStream_.window().diagnosticHoldTicks();
      }
      const auto &timers = sceneScript_.diagnosticTimerFramesLeft();
      std::copy(timers.begin(), timers.end(), markers.timerFramesLeft.begin());
      mapViewer_.setWaitMarkers(markers);
    }
  }

  orphen::ported::camera::CameraGroundSampler PortRuntime::cameraGroundSampler()
  {
    const auto *loadedMap = mapViewer_.loadedMap();
    if (loadedMap == nullptr)
    {
      return {};
    }

    // FUN_00227798, used by FUN_00216aa0 to keep the eye out of the floor.
    return [loadedMap](float x, float y, float z) -> std::optional<float>
    {
      const auto hit = queryPsm2GroundAt(*loadedMap, x, y, z);
      if (!hit.has_value())
      {
        return std::nullopt;
      }
      return hit->height;
    };
  }

} // namespace orphen::port
