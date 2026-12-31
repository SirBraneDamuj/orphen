#include "platform/sdl_gl_window.h"
#include "harness/map_viewer.h"
#include "harness/battle_scenario.h"
#include "harness/control_script.h"
#include "harness/control_server.h"
#include "harness/story_map.h"
#include "harness/story_routes.h"
#include "harness/audio_device.h"
#include "harness/movie_player.h"
#include "runtime/port_runtime.h"
#include "ported/entity/actor_frame_update.h"
#include "ported/input/original_analog_stick.h"
#include "ported/psm2/psm2_collision_groups.h"
#include "ported/scene/title_screen.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>

namespace
{

  void printUsage(const char *programName)
  {
    std::cout << "Usage: " << programName
              << " [--psm2 <decoded-map.psm2> | --disc-root <dir> [--scene sNN_eMMM]]"
                 " [--load-only] [--scene-tree] [--frames <count>] [--spawn x,y,z]"
                 " [--elf <SLUS_200.11>] [--scr-report] [--scr-tick] [--actor-report]\n"
                 "  --scene         the scene to load. Left off, --disc-root boots\n"
                 "                  into s12_e010, the title screen -- the scene\n"
                 "                  FUN_002000C0 names at power-on. START or Cross\n"
                 "                  there loads s01_e012.\n"
                 "  --elf           read static tables (entity descriptors, actor\n"
                 "                  behavior vtables) from the retail executable.\n"
                 "                  Defaults to SLUS_200.11 in the disc root.\n"
                 "  --voice-index   VOICE.BIN, or an EE dump holding the copy of its\n"
                 "                  table the game loads at boot. Sets how long each\n"
                 "                  line of dialogue holds. Defaults to searching the\n"
                 "                  disc root for either.\n"
                 "  --from-scene <sNN_eMMM>\n"
                 "                  name the scene the player arrived from, seeding\n"
                 "                  the pair opcode 0x3A reads. s01_e014 branches on\n"
                 "                  it, and without it a direct load takes that\n"
                 "                  switch's default arm.\n"
                 "  --island-map    with --from-scene or --route, arrive by way of\n"
                 "                  the island map if the two scenes are in\n"
                 "                  different areas, as the game would.\n"
                 "  --arrive-at x,y,z\n"
                 "                  load the scene as a warp (opcode 0x8C) into it\n"
                 "                  would: the lead is placed at that point, height\n"
                 "                  kept, instead of at the scene's defaults block.\n"
                 "  --route <route>[:<moment>]\n"
                 "                  load a story moment with the flags, departure\n"
                 "                  scene and arrival point it has in play. With no\n"
                 "                  moment, the first one in --scene. `--route list`\n"
                 "                  prints them. --from-scene and --arrive-at win\n"
                 "                  over the route's own.\n"
                 "  --story-map     open on the story map: every moment --route knows,\n"
                 "                  joined up in story order. Click one to start\n"
                 "                  there. F6 opens it at any time.\n"
                 "  --scr-report    print the scene script inventory after loading.\n"
                 "  --glyph-report  print the dialogue window's 300 glyph slots read\n"
                 "                  back as text whenever they change, next to what\n"
                 "                  the renderer submitted. A letter missing from the\n"
                 "                  slots is a dialogue bug; one present there but not\n"
                 "                  drawn is a renderer bug.\n"
                 "  --scr-dump <p>  write the decoded scene script blob out, exactly as\n"
                 "                  the interpreter sees it.\n"
                 "  --wait-markers  top-left panel showing which cutscene wait is\n"
                 "                  holding the scene: 0x1A voice, 0x0C hold, or a\n"
                 "                  FUN_0025ce30 scheduler timer.\n"
                 "  --no-battle-logo\n"
                 "                  run the US battle scripts as shipped, without the\n"
                 "                  JP battle logo. By default the port brings it\n"
                 "                  back: 98 calls in 52 battles, 13 switched back on\n"
                 "                  and 85 put back in from the JP scripts. Not\n"
                 "                  original US behaviour. --battle-logo is still\n"
                 "                  accepted and changes nothing.\n"
                 "  --no-scr-tick   stop running the scene script's per-frame entry\n"
                 "                  and its object-script slots. On by default.\n"
                 "  --actor-report  print which actor behavior each spawned entity\n"
                 "                  dispatches to, and which of them are ported.\n"
                 "  --inventory-report\n"
                 "                  at the end of the run, hexdump DAT_003437A0 (the\n"
                 "                  loadout) through DAT_003437B8's 128 item counts\n"
                 "                  laid out as at 0x003437A0, to diff against PCSX2.\n"
                 "  --battle-report print the battle module's loadout-to-button\n"
                 "                  binding, the party the scene built, and every\n"
                 "                  frame the player's action byte or state moved.\n"
                 "  --battle-vm-trace\n"
                 "                  print every instruction FUN_0023FD30's three\n"
                 "                  battle-script loops execute: frame, block, pc,\n"
                 "                  the eight bytes there and the incoming yield.\n"
                 "  --hold-triangle <first>-<last>   hold one face button across an\n"
                 "  --hold-circle   <first>-<last>   inclusive 1-based frame range,\n"
                 "  --hold-cross    <first>-<last>   pressed on the first frame only.\n"
                 "  --hold-square   <first>-<last>   The battle module's five action\n"
                 "                  pairs are press-and-release, so a one-frame\n"
                 "                  --press-* pulse enters a charge and leaves it on\n"
                 "                  the same frame and never fires anything.\n"
                 "  --hold-up       <first>-<last>   hold one D-pad direction the\n"
                 "  --hold-down     <first>-<last>   same way. The target cycler\n"
                 "  --hold-left     <first>-<last>   reads the newly-pressed word,\n"
                 "  --hold-right    <first>-<last>   so a range is one step: Left and\n"
                 "                  Right walk the enemies one at a time and Up and\n"
                 "                  Down jump half the table across.\n"
                 "  --hold-start    <first>-<last>   hold Start the same way; in the\n"
                 "                  field a press pauses and the next one resumes.\n"
                 "  --scenario <file>  a timed battle test: held buttons, starting\n"
                 "                  hit points and expectations checked as the run\n"
                 "                  goes. Prints PASS/FAIL per expectation and exits 1\n"
                 "                  on a failure. Syntax: src/harness/battle_scenario.h.\n"
                 "  --spell-power-scale <f>\n"
                 "                  multiply the player's spell power by <f> on the\n"
                 "                  way into the party record. A debug cheat for\n"
                 "                  getting through a boss quickly; 1.0 (the default)\n"
                 "                  is the shipped behaviour, and anything else makes\n"
                 "                  the run unusable as a fidelity check.\n"
                 "  --model-report  parse every grp record in the scene bundle and\n"
                 "                  print its geometry counts.\n"
                 "  --no-screen-smear  skip FUN_00201a38's feedback quad, so the same\n"
                 "                  frame can be captured with and without the smear.\n"
                 "  --no-depth-blur skip FUN_002020A8's depth-of-field passes.\n"
                 "  --frame-stats   print where each frame's time goes, once per\n"
                 "                  second. Windowed runs only.\n"
                 "  --render-bench <N>\n"
                 "                  draw each frame N times before presenting, so the\n"
                 "                  render cost can be measured past the compositor's\n"
                 "                  refresh pacing. Implies --frame-stats.\n"
                 "  --push-probe\n"
                 "                  log every embedded-corner push-out evaluation\n"
                 "                  (including mask 0) and every collision-group\n"
                 "                  rotation. Inert unless passed.\n"
                 "  --snapshot-at <frame>\n"
                 "                  write the 'G' diagnostic snapshot at <frame>\n"
                 "                  without a keypress, so a headless run can\n"
                 "                  produce one and two builds can be diffed.\n"
                 "  --lead <type>   who leads into the first scene: 1 Orphen (the\n"
                 "                  default), 5 Sephy, 4 Magnus.\n"
                 "  --fly-camera <game | x,y,z,yaw,pitch>\n"
                 "                  start in the F1 fly camera, on the game camera or\n"
                 "                  at a game-space eye with yaw and pitch in degrees\n"
                 "                  (yaw 0 looks along +x, positive pitch looks up).\n"
                 "  --select-entity <slot>\n"
                 "                  with --fly-camera, select that pool slot in the\n"
                 "                  entity tree as a click would: frame it and open\n"
                 "                  the inspector. A --screenshot then also writes\n"
                 "                  the inspector beside it, as <path>-inspector.ppm.\n"
                 "  --gallery       open the object gallery once the scene has run a\n"
                 "                  step: every type it has spawned, on a shelf of\n"
                 "                  its own, posed by its animations (GALLERY menu).\n"
                 "  --gallery-at <frame>\n"
                 "                  with --gallery, open it after this many steps\n"
                 "                  instead, so a cutscene's spawns are on it too.\n"
                 "  --gallery-type <hex>\n"
                 "                  with --gallery, start on this type id.\n"
                 "  --pick-pixel <x>,<y>\n"
                 "                  with --fly-camera, left-click that window pixel\n"
                 "                  once the fly view has been drawn, as a real click\n"
                 "                  would: a menu, a panel, the tree, or a pick in the\n"
                 "                  world. Repeatable, one click a frame, and the\n"
                 "                  pointer stays on the last so captures show hover.\n"
                 "  --script <file> drive the run with commands instead of frame\n"
                 "                  numbers: step, run_until <condition>, press, hold,\n"
                 "                  stick, place, set, print, expect, screenshot.\n"
                 "                  Headless unless it holds a screenshot; exits 1 if\n"
                 "                  an expect or run_until fails. --frames caps it.\n"
                 "                  Grammar in src/harness/control_script.h.\n"
                 "  --control-port <port>\n"
                 "                  take the same commands live over 127.0.0.1:<port>\n"
                 "                  (0 picks a free port and prints it), one per line,\n"
                 "                  each answered with what it printed. Plus pause,\n"
                 "                  resume and quit. Windowed and free-running until\n"
                 "                  told to pause; with --paused it starts held, and\n"
                 "                  with --headless there is no window and the game\n"
                 "                  only ever moves on step and run_until. After a\n"
                 "                  --script, if both are given.\n"
                 "  --control-log <file>\n"
                 "                  write the commands a --control-port session took,\n"
                 "                  as a script that replays it.\n"
                 "  --screenshot <path>[:<frame>]\n"
                 "                  run one simulation step per frame, write a PPM at\n"
                 "                  <frame> and exit. Deterministic, so two builds can\n"
                 "                  be compared pixel for pixel.\n"
                 "  --map-base-slot draw only material slot 0 of each map primitive,\n"
                 "                  the way the port did before FUN_00211230's slot\n"
                 "                  loop was ported. Diagnostic A/B.\n"
                 "  --dump-map-textures <dir>\n"
                 "                  write the decoded map texture pages out as PAM.\n"
                 "  --cycle-map-every <frames>\n"
                 "                  headless only: advance to the next scene every\n"
                 "                  N frames, exercising the map-cycle reload.\n";
  }

  // FUN_002000C0:163-165. The boot path names no scene from anywhere: it
  // writes DAT_003551F4 = 0xC and DAT_003551F0 = 10 outright, which is
  // s12_e010 -- the title screen. `--scene` is the port's way of skipping
  // that, so leaving it off is the cold boot.
  void applyDefaultScene(orphen::port::PortRuntimeConfig &config)
  {
    if (config.hasDiscScene || config.discRoot.empty())
    {
      return;
    }
    config.discScene = {orphen::ported::scene::kTitleSceneSection,
                        orphen::ported::scene::kTitleSceneEntry};
    config.hasDiscScene = true;
  }

  // --route, once every other argument is in: what was given outright wins.
  void applyRoute(orphen::port::PortRuntimeConfig &config, const std::string &spec)
  {
    const auto start = orphen::harness::resolveStoryStart(
        spec, config.hasDiscScene ? std::optional{config.discScene} : std::nullopt);
    // A fight that resumes its field scene is started from there.
    const auto &scene = start.field.has_value() ? start.field->scene : start.moment->scene;
    const auto &from = start.field.has_value() ? start.field->from : start.moment->from;
    const auto &arrival = start.field.has_value() ? start.field->spot : start.moment->arrival;
    config.discScene = orphen::harness::parseSceneName(scene);
    config.hasDiscScene = true;
    if (!config.hasFromScene && !from.empty())
    {
      config.fromScene = orphen::harness::parseSceneName(from);
      config.hasFromScene = true;
    }
    if (!config.arriveAt.has_value())
    {
      config.arriveAt = arrival.point;
      config.arriveFloorMask = config.arriveAt.has_value() ? 0u : arrival.floorMask;
    }
    config.arrivalPromptSeen = start.moment->afterFight || start.field.has_value();
    if (start.field.has_value())
    {
      orphen::port::PortRuntimeConfig::FieldVisit visit;
      visit.battle = orphen::harness::parseSceneName(start.moment->afterFight
                                                         ? start.route->moments[start.at.moment - 1].scene
                                                         : start.moment->scene)
                         .entry;
      visit.fought = start.moment->afterFight;
      visit.raisedThere = start.field->raisedThere;
      if (visit.fought)
      {
        visit.leadAfter = start.moment->lead;
      }
      config.fieldVisit = std::move(visit);
    }
    if (config.leadType == 1)
    {
      config.leadType = start.field.has_value() ? start.field->lead : start.moment->lead;
    }
    config.storyPosition = start.at;
    for (const std::uint32_t flag : start.flags)
    {
      config.setEventFlags.emplace_back(flag, 0u);
    }
    std::cout << "[route] " << start.route->id << ':' << start.moment->id << " -- "
              << start.moment->scene << ", " << start.moment->label << '\n';
  }

  // The story map's click: what `--route` on a fresh launch would have been
  // given, keeping how this one was set up (paths, reports, drawing switches)
  // and dropping what only made sense for the scene it started in.
  orphen::port::PortRuntimeConfig configForMoment(const orphen::port::PortRuntimeConfig &launch,
                                                  orphen::harness::StoryPosition position)
  {
    orphen::port::PortRuntimeConfig config = launch;
    config.decodedPsm2Path.clear();
    config.hasDiscScene = false;
    config.hasFromScene = false;
    config.arriveAt.reset();
    config.arriveFloorMask = 0;
    config.leadType = 1;
    config.arrivalPromptSeen = false;
    config.fieldVisit.reset();
    config.spawnOverride.reset();
    config.setEventFlags.clear();
    config.enemyHp.clear();
    config.placedSlots.clear();
    config.hasSetWork = false;
    config.hasArmStream = false;
    config.debugMovie = 0;
    const auto &route = orphen::harness::storyRoutes()[position.route];
    applyRoute(config, route.id + ':' + route.moments[position.moment].id);
    return config;
  }

  // Starts the game over in the same object, which the sound device, the
  // window loop and a script all hold on to. Nothing may be mixing from it.
  void restartRuntime(orphen::port::PortRuntime &runtime, const orphen::port::PortRuntimeConfig &config)
  {
    const int volume = runtime.outputVolumePercent();
    std::destroy_at(&runtime);
    std::construct_at(&runtime);
    runtime.initialize(config);
    runtime.setOutputVolumePercent(volume);
  }

  orphen::port::PortRuntimeConfig parseArgs(int argc, char **argv)
  {
    orphen::port::PortRuntimeConfig config;
    std::string routeSpec;

    for (int argumentIndex = 1; argumentIndex < argc; ++argumentIndex)
    {
      const std::string_view argument = argv[argumentIndex];
      if (argument == "--help" || argument == "-h")
      {
        printUsage(argv[0]);
        config.exitAfterUsage = true;
        return config;
      }
      if (argument == "--psm2")
      {
        if (argumentIndex + 1 >= argc)
        {
          throw std::runtime_error("--psm2 requires a path");
        }
        config.decodedPsm2Path = std::filesystem::path(argv[++argumentIndex]);
        continue;
      }
      if (argument == "--disc-root")
      {
        if (argumentIndex + 1 >= argc)
        {
          throw std::runtime_error("--disc-root requires a path");
        }
        config.discRoot = std::filesystem::path(argv[++argumentIndex]);
        continue;
      }
      if (argument == "--voice-index")
      {
        if (argumentIndex + 1 >= argc)
        {
          throw std::runtime_error("--voice-index requires a path");
        }
        config.voiceIndexPath = std::filesystem::path(argv[++argumentIndex]);
        continue;
      }
      if (argument == "--scene")
      {
        if (argumentIndex + 1 >= argc)
        {
          throw std::runtime_error("--scene requires sNN_eMMM");
        }
        config.discScene = orphen::harness::parseSceneName(argv[++argumentIndex]);
        config.hasDiscScene = true;
        continue;
      }
      if (argument == "--from-scene")
      {
        if (argumentIndex + 1 >= argc)
        {
          throw std::runtime_error("--from-scene requires sNN_eMMM");
        }
        config.fromScene = orphen::harness::parseSceneName(argv[++argumentIndex]);
        config.hasFromScene = true;
        continue;
      }
      if (argument == "--island-map")
      {
        config.viaIslandMap = true;
        continue;
      }
      if (argument == "--story-map")
      {
        config.storyMap = true;
        continue;
      }
      if (argument == "--route")
      {
        if (argumentIndex + 1 >= argc)
        {
          throw std::runtime_error("--route requires <route>[:<moment>], or list");
        }
        routeSpec = argv[++argumentIndex];
        if (routeSpec == "list")
        {
          std::cout << orphen::harness::describeStoryRoutes();
          config.exitAfterUsage = true;
          return config;
        }
        continue;
      }
      if (argument == "--no-scr-tick")
      {
        config.runScriptTick = false;
        continue;
      }

      if (argument == "--scr-tick")
      {
        config.runScriptTick = true;
        continue;
      }
      if (argument == "--actor-report")
      {
        config.printActorReport = true;
        continue;
      }
      if (argument == "--inventory-report")
      {
        config.printInventoryReport = true;
        continue;
      }
      if (argument == "--battle-vm-trace")
      {
        orphen::ported::battle::gBattleVmTrace = true;
        continue;
      }
      if (argument == "--battle-report")
      {
        config.printBattleReport = true;
        continue;
      }
      if (argument == "--sound-report")
      {
        config.printSoundReport = true;
        continue;
      }
      if (argument == "--no-scr-subproc-disp")
      {
        config.noSubprocDisplay = true;
        continue;
      }
      if (argument == "--music-solo")
      {
        config.musicSolo = true;
        continue;
      }
      if (argument == "--no-reverb")
      {
        config.noReverb = true;
        continue;
      }
      if (argument == "--sound-dump")
      {
        if (argumentIndex + 1 >= argc)
        {
          throw std::runtime_error(std::string(argument) + " requires a path");
        }
        config.soundDumpPath = argv[++argumentIndex];
        continue;
      }
      if (argument == "--hold-stick")
      {
        if (argumentIndex + 1 >= argc)
        {
          throw std::runtime_error("--hold-stick needs <angle>,<magnitude>");
        }
        const std::string value = argv[++argumentIndex];
        const std::size_t comma = value.find(',');
        const float angle = std::stof(value.substr(0, comma));
        const std::size_t secondComma = comma == std::string::npos ? comma : value.find(',', comma + 1);
        const float magnitude = comma == std::string::npos ? 128.0f : std::stof(value.substr(comma + 1));
        orphen::port::PortRuntimeConfig::HoldStickWindow window;
        window.angle = angle;
        window.magnitude = magnitude;
        if (secondComma != std::string::npos)
        {
          const std::string range = value.substr(secondComma + 1);
          const std::size_t dash = range.find('-');
          const auto first = static_cast<std::uint32_t>(std::stoul(range.substr(0, dash)));
          const auto last =
              dash == std::string::npos ? first : static_cast<std::uint32_t>(std::stoul(range.substr(dash + 1)));
          window.frames = std::make_pair(first, last);
        }
        config.holdSticks.push_back(window);
        continue;
      }
      if (argument == "--window")
      {
        if (argumentIndex + 1 >= argc)
        {
          throw std::runtime_error("--window needs <width>x<height>");
        }
        const std::string value = argv[++argumentIndex];
        const std::size_t cross = value.find('x');
        if (cross == std::string::npos)
        {
          throw std::runtime_error("--window needs <width>x<height>");
        }
        config.windowWidth = std::stoi(value.substr(0, cross));
        config.windowHeight = std::stoi(value.substr(cross + 1));
        continue;
      }
      if (argument == "--no-audio")
      {
        config.audio = false;
        continue;
      }
      if (argument == "--no-movies")
      {
        config.movies = false;
        continue;
      }
      if (argument == "--movie")
      {
        if (argumentIndex + 1 >= argc)
        {
          throw std::runtime_error("--movie needs an id, 1..19");
        }
        config.debugMovie = std::stoi(argv[++argumentIndex]);
        continue;
      }
      if (argument == "--probe")
      {
        if (argumentIndex + 1 >= argc)
        {
          throw std::runtime_error("--probe needs x,y,z[,radius]");
        }
        const std::string value = argv[++argumentIndex];
        float parsed[4] = {0.0f, 0.0f, 0.0f, 2.0f};
        std::size_t start = 0;
        for (int field = 0; field < 4 && start <= value.size(); ++field)
        {
          const std::size_t comma = value.find(',', start);
          parsed[field] = std::stof(value.substr(start, comma - start));
          if (comma == std::string::npos)
          {
            break;
          }
          start = comma + 1;
        }
        config.probeCentre = orphen::ported::psm2::Vec3{parsed[0], parsed[1], parsed[2]};
        config.probeRadius = parsed[3];
        continue;
      }
      if (argument == "--lighting-floor")
      {
        config.applyLightFloor = true;
        continue;
      }
      if (argument == "--lighting-no-entity-floor")
      {
        config.applyEntityLightFloor = false;
        continue;
      }
      if (argument == "--lighting-no-unlit")
      {
        config.applyUnlitFlag = false;
        continue;
      }
      if (argument == "--lighting-no-points")
      {
        config.suppressPointLights = true;
        continue;
      }
      if (argument == "--pose-report")
      {
        if (argumentIndex + 1 >= argc)
        {
          throw std::runtime_error("--pose-report requires a pool slot");
        }
        config.poseReportSlot = std::stoi(argv[++argumentIndex]);
        config.printModelReport = true;
        continue;
      }
      if (argument == "--map-no-blend")
      {
        config.suppressMapBlend = true;
        continue;
      }
      if (argument == "--no-screen-smear")
      {
        config.suppressScreenSmear = true;
        continue;
      }
      if (argument == "--no-depth-blur")
      {
        config.suppressDepthBlur = true;
        continue;
      }
      if (argument == "--map-base-slot")
      {
        config.mapBaseSlotOnly = true;
        continue;
      }
      if (argument == "--entity-bound-texture")
      {
        config.entityBoundTextureOnly = true;
        continue;
      }
      if (argument == "--wait-markers")
      {
        config.waitMarkers = true;
        continue;
      }
      if (argument == "--battle-logo" || argument == "--no-battle-logo")
      {
        config.battleLogo = argument == "--battle-logo";
        continue;
      }
      if (argument == "--scr-dump")
      {
        if (argumentIndex + 1 >= argc)
        {
          throw std::runtime_error("--scr-dump needs a path");
        }
        config.scrDumpPath = argv[++argumentIndex];
        continue;
      }
      if (argument == "--no-background")
      {
        config.drawBackgroundModels = false;
        continue;
      }
      if (argument == "--no-haze")
      {
        config.drawHazeField = false;
        continue;
      }
      if (argument == "--dump-scene-resources")
      {
        if (argumentIndex + 1 >= argc)
        {
          throw std::runtime_error("--dump-scene-resources needs a directory");
        }
        config.dumpSceneResourcesPath = argv[++argumentIndex];
        continue;
      }
      if (argument == "--dump-map-textures")
      {
        if (argumentIndex + 1 >= argc)
        {
          throw std::runtime_error("--dump-map-textures needs a directory");
        }
        config.dumpMapTexturesPath = argv[++argumentIndex];
        continue;
      }
      if (argument == "--lighting-unlit")
      {
        config.applyUnlitFlag = true;
        continue;
      }
      if (argument == "--lighting-all")
      {
        config.applyLightFloor = true;
        config.applyUnlitFlag = true;
        continue;
      }
      if (argument == "--lighting-no-floor" || argument == "--lighting-unlit")
      {
        // Both kept as accepted aliases for what is now the default, so older
        // command lines still mean the same picture.
        config.applyLightFloor = false;
        config.applyUnlitFlag = true;
        continue;
      }
      if (argument == "--gleam-report")
      {
        config.printGleamReport = true;
        config.printRenderReport = true;
        continue;
      }
      if (argument == "--render-report")
      {
        config.printRenderReport = true;
        continue;
      }
      if (argument == "--frame-stats")
      {
        config.printFrameStats = true;
        continue;
      }
      if (argument == "--no-vsync")
      {
        config.vsync = false;
        continue;
      }
      if (argument == "--render-bench")
      {
        if (argumentIndex + 1 >= argc)
        {
          throw std::runtime_error("--render-bench requires a count");
        }
        config.rendersPerFrame = static_cast<std::uint32_t>(std::stoul(std::string(argv[++argumentIndex])));
        config.printFrameStats = true;
        continue;
      }
      if (argument == "--screenshot")
      {
        if (argumentIndex + 1 >= argc)
        {
          throw std::runtime_error("--screenshot needs <path>[:<frame>]");
        }
        std::string value = argv[++argumentIndex];
        // Split on the last colon so a drive letter survives.
        const std::size_t colon = value.rfind(':');
        if (colon != std::string::npos && colon > 1)
        {
          config.screenshotFrame = static_cast<std::uint32_t>(std::stoul(value.substr(colon + 1)));
          value = value.substr(0, colon);
        }
        config.screenshotPath = value;
        continue;
      }
      if (argument == "--model-report")
      {
        config.printModelReport = true;
        continue;
      }
      if (argument == "--hide-slots")
      {
        if (argumentIndex + 1 >= argc)
        {
          throw std::runtime_error("--hide-slots needs <slot>[,<slot>...]");
        }
        std::string value{argv[++argumentIndex]};
        std::size_t start = 0;
        while (start <= value.size())
        {
          const std::size_t comma = value.find(',', start);
          const std::string token =
              value.substr(start, comma == std::string::npos ? std::string::npos : comma - start);
          if (!token.empty())
          {
            config.hideSlots.push_back(std::stoi(token));
          }
          if (comma == std::string::npos)
          {
            break;
          }
          start = comma + 1;
        }
        continue;
      }
      if (argument == "--push-probe")
      {
        orphen::ported::entity::gPushProbe = true;
        orphen::ported::psm2::gGroupProbe = true;
        continue;
      }
      if (argument == "--snapshot-at")
      {
        if (argumentIndex + 1 >= argc)
        {
          throw std::runtime_error("--snapshot-at needs a frame number");
        }
        config.snapshotFrame =
            static_cast<std::uint32_t>(std::stoul(std::string(argv[++argumentIndex])));
        continue;
      }
      if (argument == "--set-work")
      {
        if (argumentIndex + 1 >= argc)
        {
          throw std::runtime_error("--set-work needs <index>=<value>[:<frame>]");
        }
        const std::string value{argv[++argumentIndex]};
        const std::size_t equals = value.find('=');
        if (equals == std::string::npos)
        {
          throw std::runtime_error("--set-work needs <index>=<value>[:<frame>]");
        }
        const std::size_t colon = value.find(':', equals);
        config.setWorkIndex = static_cast<std::uint32_t>(std::stoul(value.substr(0, equals)));
        config.setWorkValue = static_cast<std::uint32_t>(
            std::stoul(value.substr(equals + 1, colon == std::string::npos
                                                    ? std::string::npos
                                                    : colon - equals - 1)));
        config.setWorkFrame =
            colon == std::string::npos
                ? 1u
                : static_cast<std::uint32_t>(std::stoul(value.substr(colon + 1)));
        config.hasSetWork = true;
        continue;
      }
      if (argument == "--enemy-hp")
      {
        if (argumentIndex + 1 >= argc)
        {
          throw std::runtime_error("--enemy-hp needs <slot>=<hp>[:<frame>]");
        }
        const std::string value{argv[++argumentIndex]};
        const std::size_t equals = value.find('=');
        if (equals == std::string::npos)
        {
          throw std::runtime_error("--enemy-hp needs <slot>=<hp>[:<frame>]");
        }
        const std::size_t colon = value.find(':', equals);
        orphen::port::PortRuntimeConfig::EnemyHpProbe probe;
        probe.slot = static_cast<std::uint32_t>(std::stoul(value.substr(0, equals)));
        probe.value = static_cast<std::uint32_t>(
            std::stoul(value.substr(equals + 1, colon == std::string::npos
                                                    ? std::string::npos
                                                    : colon - equals - 1)));
        probe.frame =
            colon == std::string::npos
                ? 1u
                : static_cast<std::uint32_t>(std::stoul(value.substr(colon + 1)));
        config.enemyHp.push_back(probe);
        continue;
      }
      if (argument == "--lead")
      {
        if (argumentIndex + 1 >= argc)
        {
          throw std::runtime_error("--lead needs an entity type, 1 to 7");
        }
        const std::string value{argv[++argumentIndex]};
        if (value.size() != 1 || value[0] < '1' || value[0] > '7')
        {
          throw std::runtime_error("--lead needs an entity type, 1 to 7, got " + value);
        }
        config.leadType = static_cast<std::int16_t>(value[0] - '0');
        continue;
      }
      if (argument == "--set-event-flag")
      {
        if (argumentIndex + 1 >= argc)
        {
          throw std::runtime_error("--set-event-flag needs <id>[:<frame>]");
        }
        const std::string value{argv[++argumentIndex]};
        const std::size_t colon = value.find(':');
        // Decimal or 0x hex. stoul's default base reads "0x784" as flag 0, so
        // the whole of each part has to be used up or it is an error. With no
        // frame the flag stands before the scene's init entry, as one carried in
        // from the scene before would; init is where a scene picks its party.
        const auto number = [&value](const std::string &text)
        {
          const bool hex = text.rfind("0x", 0) == 0 || text.rfind("0X", 0) == 0;
          std::size_t used = 0;
          unsigned long parsed = 0;
          try
          {
            parsed = std::stoul(text, &used, hex ? 16 : 10);
          }
          catch (const std::exception &)
          {
            used = 0;
          }
          if (used == 0 || used != text.size())
          {
            throw std::runtime_error("--set-event-flag needs <id>[:<frame>], got " + value);
          }
          return static_cast<std::uint32_t>(parsed);
        };
        config.setEventFlags.emplace_back(
            number(value.substr(0, colon)),
            colon == std::string::npos ? 0u : number(value.substr(colon + 1)));
        continue;
      }
      if (argument == "--arm-stream")
      {
        if (argumentIndex + 1 >= argc)
        {
          throw std::runtime_error("--arm-stream needs <streamHex>[:<frame>]");
        }
        const std::string value{argv[++argumentIndex]};
        const std::size_t colon = value.find(':');
        config.armStreamOffset =
            static_cast<std::uint32_t>(std::stoul(value.substr(0, colon), nullptr, 16));
        config.armStreamFrame =
            colon == std::string::npos
                ? 1u
                : static_cast<std::uint32_t>(std::stoul(value.substr(colon + 1)));
        config.hasArmStream = true;
        continue;
      }
      if (argument == "--scr-trace-range")
      {
        if (argumentIndex + 1 >= argc)
        {
          throw std::runtime_error("--scr-trace-range needs <lowHex>-<highHex>");
        }
        const std::string range{argv[++argumentIndex]};
        const std::size_t dash = range.find('-');
        if (dash == std::string::npos)
        {
          throw std::runtime_error("--scr-trace-range needs <lowHex>-<highHex>");
        }
        config.scrTraceRangeLow = static_cast<std::uint32_t>(std::stoul(range.substr(0, dash), nullptr, 16));
        config.scrTraceRangeHigh = static_cast<std::uint32_t>(std::stoul(range.substr(dash + 1), nullptr, 16));
        config.hasScrTraceRange = true;
        continue;
      }
      if (argument == "--spell-power-scale")
      {
        if (argumentIndex + 1 >= argc)
        {
          throw std::runtime_error("--spell-power-scale needs a multiplier");
        }
        config.spellPowerScale = std::stof(argv[++argumentIndex]);
        continue;
      }
      if (argument == "--draw-distance")
      {
        if (argumentIndex + 1 >= argc)
        {
          throw std::runtime_error("--draw-distance needs a value");
        }
        config.drawDistanceOverride = std::stof(argv[++argumentIndex]);
        continue;
      }
      if (argument == "--glyph-report")
      {
        config.printGlyphReport = true;
        continue;
      }
      if (argument == "--scr-report")
      {
        config.printScriptReport = true;
        continue;
      }
      if (argument == "--elf")
      {
        if (argumentIndex + 1 >= argc)
        {
          throw std::runtime_error("--elf requires a path to SLUS_200.11");
        }
        config.executablePath = std::filesystem::path(argv[++argumentIndex]);
        continue;
      }
      if (argument == "--spawn")
      {
        if (argumentIndex + 1 >= argc)
        {
          throw std::runtime_error("--spawn requires x,y,z");
        }
        const std::string value = argv[++argumentIndex];
        const std::size_t firstComma = value.find(',');
        const std::size_t secondComma = firstComma == std::string::npos ? std::string::npos
                                                                       : value.find(',', firstComma + 1);
        if (firstComma == std::string::npos || secondComma == std::string::npos)
        {
          throw std::runtime_error("--spawn expects x,y,z");
        }
        orphen::ported::psm2::Vec3 spawn;
        spawn.x = std::stof(value.substr(0, firstComma));
        spawn.y = std::stof(value.substr(firstComma + 1, secondComma - firstComma - 1));
        spawn.z = std::stof(value.substr(secondComma + 1));
        config.spawnOverride = spawn;
        continue;
      }
      if (argument == "--arrive-at")
      {
        if (argumentIndex + 1 >= argc)
        {
          throw std::runtime_error("--arrive-at requires x,y,z");
        }
        const std::string value = argv[++argumentIndex];
        const std::size_t firstComma = value.find(',');
        const std::size_t secondComma = firstComma == std::string::npos ? std::string::npos
                                                                       : value.find(',', firstComma + 1);
        if (firstComma == std::string::npos || secondComma == std::string::npos)
        {
          throw std::runtime_error("--arrive-at expects x,y,z");
        }
        orphen::ported::psm2::Vec3 arrival;
        arrival.x = std::stof(value.substr(0, firstComma));
        arrival.y = std::stof(value.substr(firstComma + 1, secondComma - firstComma - 1));
        arrival.z = std::stof(value.substr(secondComma + 1));
        config.arriveAt = arrival;
        continue;
      }
      if (argument == "--place-slot")
      {
        if (argumentIndex + 1 >= argc)
        {
          throw std::runtime_error("--place-slot requires slot,x,y,z[:first-last]");
        }
        const std::string value = argv[++argumentIndex];
        std::vector<std::string> fields;
        std::size_t start = 0;
        while (true)
        {
          const std::size_t comma = value.find(',', start);
          fields.push_back(value.substr(start, comma - start));
          if (comma == std::string::npos)
          {
            break;
          }
          start = comma + 1;
        }
        if (fields.size() != 4)
        {
          throw std::runtime_error("--place-slot expects slot,x,y,z[:first-last]");
        }
        orphen::port::PortRuntimeConfig::PlacedSlot placed;
        placed.slot = std::stoi(fields[0]);
        placed.position.x = std::stof(fields[1]);
        placed.position.y = std::stof(fields[2]);
        // The last field may carry an inclusive frame window, so one run can
        // pin the lead on a door, let go, and pin it on the next scene's.
        const std::size_t colon = fields[3].find(':');
        placed.position.z = std::stof(fields[3].substr(0, colon));
        if (colon != std::string::npos)
        {
          const std::string window = fields[3].substr(colon + 1);
          const std::size_t dash = window.find('-');
          if (dash == std::string::npos)
          {
            throw std::runtime_error("--place-slot's frame window is <first>-<last>");
          }
          placed.firstFrame = static_cast<std::uint32_t>(std::stoul(window.substr(0, dash)));
          placed.lastFrame = static_cast<std::uint32_t>(std::stoul(window.substr(dash + 1)));
        }
        config.placedSlots.push_back(placed);
        continue;
      }
      if (argument == "--load-only")
      {
        config.loadOnly = true;
        continue;
      }
      if (argument == "--debug-overlay")
      {
        config.debugOverlay = true;
        continue;
      }
      if (argument == "--fly-camera")
      {
        if (argumentIndex + 1 >= argc)
        {
          throw std::runtime_error("--fly-camera needs game or x,y,z,yaw,pitch");
        }
        const std::string value = argv[++argumentIndex];
        config.flyCamera = true;
        if (value != "game")
        {
          std::array<float, 5> pose{};
          std::stringstream fields(value);
          std::string field;
          std::size_t count = 0;
          while (std::getline(fields, field, ',') && count < pose.size())
          {
            pose[count++] = std::stof(field);
          }
          if (count != pose.size())
          {
            throw std::runtime_error("--fly-camera needs game or x,y,z,yaw,pitch");
          }
          config.flyCameraPose = pose;
        }
        continue;
      }
      if (argument == "--gallery")
      {
        config.gallery = true;
        continue;
      }
      if (argument == "--gallery-at" || argument == "--gallery-type")
      {
        if (argumentIndex + 1 >= argc)
        {
          throw std::runtime_error(std::string(argument) + " needs a value");
        }
        config.gallery = true;
        const std::string value = argv[++argumentIndex];
        if (argument == "--gallery-at")
        {
          config.galleryAt = static_cast<std::uint32_t>(std::stoul(value));
        }
        else
        {
          config.galleryType = static_cast<std::int32_t>(std::stoul(value, nullptr, 16));
        }
        continue;
      }
      if (argument == "--select-entity")
      {
        if (argumentIndex + 1 >= argc)
        {
          throw std::runtime_error("--select-entity needs a pool slot");
        }
        config.selectEntity = static_cast<std::size_t>(std::stoul(argv[++argumentIndex]));
        continue;
      }
      if (argument == "--pick-pixel")
      {
        if (argumentIndex + 1 >= argc)
        {
          throw std::runtime_error("--pick-pixel needs x,y");
        }
        const std::string value = argv[++argumentIndex];
        const std::size_t comma = value.find(',');
        if (comma == std::string::npos)
        {
          throw std::runtime_error("--pick-pixel needs x,y");
        }
        config.pickPixels.push_back(
            std::array<int, 2>{std::stoi(value.substr(0, comma)), std::stoi(value.substr(comma + 1))});
        continue;
      }
      if (argument == "--scene-tree")
      {
        config.printSceneTree = true;
        continue;
      }
      if (argument == "--press-confirm")
      {
        if (argumentIndex + 1 >= argc)
        {
          throw std::runtime_error(std::string(argument) + " requires a frame number");
        }
        // Comma-separated, so one run can open a chest and then dismiss the
        // caption it raises.
        const std::string frames{argv[++argumentIndex]};
        for (std::size_t start = 0; start < frames.size();)
        {
          const std::size_t comma = frames.find(',', start);
          const std::string one = frames.substr(start, comma - start);
          if (!one.empty())
          {
            config.pressConfirmFrames.push_back(static_cast<std::uint32_t>(std::stoul(one)));
          }
          if (comma == std::string::npos)
          {
            break;
          }
          start = comma + 1;
        }
        continue;
      }
      if (argument == "--damage")
      {
        if (argumentIndex + 1 >= argc)
        {
          throw std::runtime_error(std::string(argument) + " requires <frame>[:<kind>]");
        }
        const std::string frames{argv[++argumentIndex]};
        for (std::size_t start = 0; start < frames.size();)
        {
          const std::size_t comma = frames.find(',', start);
          const std::string one = frames.substr(start, comma - start);
          if (!one.empty())
          {
            const std::size_t colon = one.find(':');
            const std::uint32_t frame =
                static_cast<std::uint32_t>(std::stoul(one.substr(0, colon)));
            const int kind =
                colon == std::string::npos ? 2 : std::stoi(one.substr(colon + 1));
            config.damageFrames.emplace_back(frame, kind);
          }
          if (comma == std::string::npos)
          {
            break;
          }
          start = comma + 1;
        }
        continue;
      }
      if (argument == "--press-attack")
      {
        if (argumentIndex + 1 >= argc)
        {
          throw std::runtime_error(std::string(argument) + " requires a frame number");
        }
        // Circle, on the listed frames. Same shape as --press-confirm: a
        // headless or captured run has no pad, and the sword swing is the one
        // player state that cannot be reached any other way.
        const std::string frames{argv[++argumentIndex]};
        for (std::size_t start = 0; start < frames.size();)
        {
          const std::size_t comma = frames.find(',', start);
          const std::string one = frames.substr(start, comma - start);
          if (!one.empty())
          {
            config.pressAttackFrames.push_back(static_cast<std::uint32_t>(std::stoul(one)));
          }
          if (comma == std::string::npos)
          {
            break;
          }
          start = comma + 1;
        }
        continue;
      }
      // --hold-triangle / --hold-circle / --hold-cross / --hold-square, each
      // taking `<first>-<last>` in 1-based frames. See PortRuntimeConfig for
      // why a press list is not enough for the battle module.
      {
        static const struct { const char *flag; int index; } kHoldFlags[] = {
            {"--hold-triangle", 0}, {"--hold-circle", 1},
            {"--hold-cross", 2},    {"--hold-square", 3},
            {"--hold-up", 4},       {"--hold-right", 5},
            {"--hold-down", 6},     {"--hold-left", 7},
            {"--hold-start", 8}};
        bool matched = false;
        for (const auto &entry : kHoldFlags)
        {
          if (argument != entry.flag)
          {
            continue;
          }
          matched = true;
          if (argumentIndex + 1 >= argc)
          {
            throw std::runtime_error(std::string(entry.flag) + " expects <first>-<last>");
          }
          const std::string range = argv[++argumentIndex];
          const std::size_t dash = range.find('-');
          if (dash == std::string::npos)
          {
            throw std::runtime_error(std::string(entry.flag) + " expects <first>-<last>");
          }
          const std::uint32_t first =
              static_cast<std::uint32_t>(std::stoul(range.substr(0, dash)));
          const std::uint32_t last =
              static_cast<std::uint32_t>(std::stoul(range.substr(dash + 1)));
          config.holdFaceButtons[entry.index].emplace_back(first, last);
          break;
        }
        if (matched)
        {
          continue;
        }
      }

      if (argument == "--scenario")
      {
        if (argumentIndex + 1 >= argc)
        {
          throw std::runtime_error(std::string(argument) + " requires a file");
        }
        config.scenario = orphen::harness::loadBattleScenario(argv[++argumentIndex]);
        // Its holds are ordinary --hold-* ranges, so both frame loops press
        // them exactly as they would the flag.
        for (const auto &hold : config.scenario->holds)
        {
          config.holdFaceButtons[hold.button].emplace_back(hold.first, hold.last);
        }
        continue;
      }

      if (argument == "--control-port")
      {
        if (argumentIndex + 1 >= argc)
        {
          throw std::runtime_error(std::string(argument) + " requires a port (0 picks a free one)");
        }
        config.controlPort = std::stoi(std::string(argv[++argumentIndex]));
        continue;
      }
      if (argument == "--control-log")
      {
        if (argumentIndex + 1 >= argc)
        {
          throw std::runtime_error(std::string(argument) + " requires a file");
        }
        config.controlLogPath = argv[++argumentIndex];
        continue;
      }
      if (argument == "--headless")
      {
        config.controlHeadless = true;
        continue;
      }
      if (argument == "--paused")
      {
        config.controlPaused = true;
        continue;
      }
      if (argument == "--script")
      {
        if (argumentIndex + 1 >= argc)
        {
          throw std::runtime_error(std::string(argument) + " requires a file");
        }
        config.scriptPath = argv[++argumentIndex];
        continue;
      }

      if (argument == "--press-jump")
      {
        if (argumentIndex + 1 >= argc)
        {
          throw std::runtime_error(std::string(argument) + " requires a frame number");
        }
        // Square, on the listed frames. Same shape as --press-attack.
        const std::string frames{argv[++argumentIndex]};
        for (std::size_t start = 0; start < frames.size();)
        {
          const std::size_t comma = frames.find(',', start);
          const std::string one = frames.substr(start, comma - start);
          if (!one.empty())
          {
            config.pressJumpFrames.push_back(static_cast<std::uint32_t>(std::stoul(one)));
          }
          if (comma == std::string::npos)
          {
            break;
          }
          start = comma + 1;
        }
        continue;
      }
      if (argument == "--hold-attack")
      {
        if (argumentIndex + 1 >= argc)
        {
          throw std::runtime_error(std::string(argument) + " needs <first>-<last>");
        }
        const std::string range{argv[++argumentIndex]};
        const std::size_t dash = range.find('-');
        if (dash == std::string::npos)
        {
          throw std::runtime_error("--hold-attack needs <first>-<last>");
        }
        config.holdAttackFrom = static_cast<std::uint32_t>(std::stoul(range.substr(0, dash)));
        config.holdAttackTo = static_cast<std::uint32_t>(std::stoul(range.substr(dash + 1)));
        continue;
      }
      if (argument == "--press-magic")
      {
        if (argumentIndex + 1 >= argc)
        {
          throw std::runtime_error(std::string(argument) + " requires a frame number");
        }
        // Triangle, on the listed frames. The magic cast, state 0x1D.
        const std::string frames{argv[++argumentIndex]};
        for (std::size_t start = 0; start < frames.size();)
        {
          const std::size_t comma = frames.find(',', start);
          const std::string one = frames.substr(start, comma - start);
          if (!one.empty())
          {
            config.pressMagicFrames.push_back(static_cast<std::uint32_t>(std::stoul(one)));
          }
          if (comma == std::string::npos)
          {
            break;
          }
          start = comma + 1;
        }
        continue;
      }
      if (argument == "--cycle-map-every")
      {
        if (argumentIndex + 1 >= argc)
        {
          throw std::runtime_error(std::string(argument) + " requires a frame count");
        }
        config.cycleMapEveryFrames = static_cast<std::uint32_t>(std::stoul(std::string(argv[++argumentIndex])));
        continue;
      }
      if (argument == "--frames" || argument == "--script-frames")
      {
        if (argumentIndex + 1 >= argc)
        {
          throw std::runtime_error(std::string(argument) + " requires a count");
        }
        config.headlessFrameCount = static_cast<std::uint32_t>(std::stoul(std::string(argv[++argumentIndex])));
        continue;
      }

      throw std::runtime_error("unknown argument: " + std::string(argument));
    }

    if (!routeSpec.empty())
    {
      applyRoute(config, routeSpec);
    }
    applyDefaultScene(config);
    return config;
  }

  // --frame-stats. Accumulated over a second's worth of frames and printed as
  // one block, because a per-frame number jitters too much to compare against.
  struct LoopStats
  {
    std::uint64_t simMicros = 0;
    std::uint64_t renderMicros = 0;
    std::uint64_t swapMicros = 0;
    std::uint64_t clearMicros = 0;
    std::uint32_t simSteps = 0;
    // Presented frames. Under --render-bench this is smaller than the render
    // count, so the two are divided by different denominators: simulation and
    // present happen once per displayed frame, the render phases N times.
    std::uint32_t displayedFrames = 0;
  };

  constexpr std::uint32_t kFrameStatsWindow = 60;

  std::uint64_t microsSince(const std::chrono::steady_clock::time_point &start)
  {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now() - start)
            .count());
  }

  void printFrameStats(const LoopStats &loop,
                       const orphen::harness::RenderStats &render)
  {
    const auto frames = render.frames != 0 ? render.frames : 1u;
    const auto displayed = loop.displayedFrames != 0 ? loop.displayedFrames : 1u;
    const double scale = 1000.0 * static_cast<double>(frames); // micros -> ms/render
    const double displayScale = 1000.0 * static_cast<double>(displayed);
    const auto ms = [scale](std::uint64_t micros) {
      return static_cast<double>(micros) / scale;
    };
    const auto msDisplayed = [displayScale](std::uint64_t micros) {
      return static_cast<double>(micros) / displayScale;
    };
    const auto perFrame = [frames](std::uint64_t total) {
      return static_cast<double>(total) / static_cast<double>(frames);
    };

    // Swap is excluded from the ceiling: with vsync on it is idle waiting for
    // the refresh, not work, and including it would make every frame look like
    // exactly one refresh interval no matter how much headroom there was.
    const double workMs = msDisplayed(loop.simMicros) + ms(loop.renderMicros);

    std::cout << "[frame-stats] " << frames << " renders / " << displayed
              << " frames | work " << std::fixed << std::setprecision(2) << workMs
              << " ms/frame (" << (workMs > 0.0 ? 1000.0 / workMs : 0.0) << " fps ceiling)"
              << " | sim " << msDisplayed(loop.simMicros)
              << " render " << ms(loop.renderMicros)
              << " swap-wait " << msDisplayed(loop.swapMicros) << '\n';
    std::cout << "[frame-stats]   map      " << ms(render.mapDrawMicros) << " ms  "
              << perFrame(render.mapPrimitives) << " prim  "
              << perFrame(render.mapTriangles) << " tri  "
              << perFrame(render.mapBatches) << " batches  "
              << perFrame(render.mapTextureBinds) << " binds\n";
    std::cout << "[frame-stats]   entities " << ms(render.entityDrawMicros) << " ms  "
              << perFrame(render.entityModels) << " models  "
              << perFrame(render.entityPrimitives) << " prim  "
              << perFrame(render.entityTriangles) << " tri  "
              << perFrame(render.entityBatches) << " batches  "
              << perFrame(render.gleamTriangles) << " gleam-tri\n";
    std::cout << "[frame-stats]   drain    " << ms(render.gpuDrainMicros)
              << " ms  (driver/GPU catching up on queued immediate-mode calls)\n";
    std::cout << "[frame-stats]   prologue " << ms(render.prologueMicros)
              << " ms  (of which matrix readback " << ms(render.matrixReadMicros)
              << ")  clear " << ms(loop.clearMicros) << '\n';
    std::cout << "[frame-stats]   sort " << ms(render.entityListMicros)
              << "  overlay " << ms(render.overlayMicros)
              << "  hud " << ms(render.hudMicros)
              << "  | lighting " << perFrame(render.lightingEvaluations)
              << "/render  transforms " << perFrame(render.vertexTransforms)
              << "/render  sim-steps "
              << static_cast<double>(loop.simSteps) / static_cast<double>(displayed)
              << "/frame\n";
    std::cout.flush();
  }

  void validateSourceConfig(const orphen::port::PortRuntimeConfig &config)
  {
    const bool hasDecodedPsm2 = !config.decodedPsm2Path.empty();
    const bool hasDiscRoot = !config.discRoot.empty();
    if (hasDecodedPsm2 == hasDiscRoot)
    {
      throw std::runtime_error("provide exactly one source: --psm2 or --disc-root");
    }
    if (!hasDiscRoot && config.hasDiscScene)
    {
      throw std::runtime_error("--scene requires --disc-root <dir>");
    }
    if (config.printSceneTree && !hasDiscRoot)
    {
      throw std::runtime_error("--scene-tree requires --disc-root <dir>");
    }
  }

} // namespace

int main(int argc, char **argv)
{
  try
  {
    const orphen::port::PortRuntimeConfig config = parseArgs(argc, argv);
    if (config.exitAfterUsage)
    {
      return 0;
    }
    validateSourceConfig(config);

    if (config.loadOnly)
    {
      // PortRuntime is ~460 KB, and main declares three of them. MSVC packs
      // the two report-only ones together but keeps the windowed one separate,
      // which put main's frame at 944,640 bytes against the 1 MB default stack
      // reserve. What is left over is enough for a headless run and not enough
      // for SDL's window and GL context creation, so the windowed path died in
      // the driver with STACK_OVERFLOW before a single line of output flushed.
      // Keep all three off the stack.
      const auto runtimeOwner = std::make_unique<orphen::port::PortRuntime>();
      orphen::port::PortRuntime &runtime = *runtimeOwner;
      runtime.initialize(config);
      runtime.printExitReports();
      return 0;
    }

    // --script. Loaded before either loop, because whether it holds a
    // `screenshot` decides which of them runs it.
    std::optional<orphen::harness::ControlScript> script;
    if (!config.scriptPath.empty())
    {
      script = orphen::harness::ControlScript::load(config.scriptPath);
    }
    const bool live = config.controlPort >= 0;
    if (!live && (config.controlHeadless || config.controlPaused || !config.controlLogPath.empty()))
    {
      throw std::runtime_error("--headless, --paused and --control-log go with --control-port");
    }
    if (live && config.controlHeadless && script.has_value() && script->needsWindow())
    {
      throw std::runtime_error("--headless: " + config.scriptPath + " takes a screenshot, which needs a window");
    }
    const bool headless = live                 ? config.controlHeadless
                          : script.has_value() ? !script->needsWindow()
                                               : config.headlessFrameCount != 0;
    if (live)
    {
      if (!script.has_value())
      {
        script.emplace();
      }
      auto server = std::make_unique<orphen::harness::ControlServer>(config.controlPort);
      // Flushed, and before the scene loads: a launcher waits on this line.
      std::cout << "[control] listening on 127.0.0.1:" << server->port() << std::endl;
      script->goLive(std::move(server), headless, config.controlPaused, config.controlLogPath);
    }

    if (headless)
    {
      // Heap, not stack -- see the note on the --load-only path above.
      const auto runtimeOwner = std::make_unique<orphen::port::PortRuntime>();
      orphen::port::PortRuntime &runtime = *runtimeOwner;
      runtime.initialize(config);

      // --sound-dump. One frame of mixer output per simulation step, which is
      // the same schedule a 60 Hz device would pull at.
      const std::size_t framesPerStep =
          static_cast<std::size_t>(orphen::ported::sound::kSpuBaseSampleRate / 60.0f);
      std::vector<float> soundDump;
      std::vector<float> stepMix(framesPerStep * 2, 0.0f);

      orphen::port::InputSnapshot input;
      // No window, so no screenshot: a script that holds one never gets here.
      orphen::harness::ControlHost scriptHost;
      scriptHost.startAt = [&](orphen::harness::StoryPosition position)
      { restartRuntime(runtime, configForMoment(config, position)); };
      // A script runs until it ends, with --frames as an optional cap.
      // Counted at the bottom, by hand: a pass that ran no step is not a frame.
      for (std::uint32_t frameIndex = 0;
           config.headlessFrameCount == 0 || frameIndex < config.headlessFrameCount;)
      {
        // The pad starts every frame released, and the flags and the script
        // press onto it. `input` itself is carried, because the stick's
        // newly-pressed edge is taken against last frame's direction bits.
        const std::uint32_t frame = frameIndex + 1;
        input.rawPressedPad = 0;
        input.rawHeldPad = 0;
        input.debugDamageKind = 0;
        input.captureSnapshotRequested = false;
        orphen::harness::applyPadFlags(config, frame, input);
        if (!orphen::harness::applyStickFlags(config, frame, input) && !config.holdSticks.empty())
        {
          // Outside every --hold-stick range: the stick is let go.
          orphen::harness::releaseStick(input);
        }
        if (script.has_value())
        {
          const auto tick = script->beginFrame(runtime, input, scriptHost);
          if (tick == orphen::harness::ControlTick::Done)
          {
            break;
          }
          if (tick != orphen::harness::ControlTick::Step)
          {
            continue;
          }
        }

        // Edge-triggered the same way the window path delivers it, so the
        // scene reload runs exactly once per request.
        input.nextMapRequested = config.cycleMapEveryFrames != 0 &&
                                 frameIndex != 0 &&
                                 frameIndex % config.cycleMapEveryFrames == 0;
        if (!runtime.update(input))
        {
          break;
        }
        if (script.has_value())
        {
          script->endFrame(runtime);
        }

        if (!config.soundDumpPath.empty())
        {
          runtime.soundEngine().mix(stepMix.data(), framesPerStep);
          soundDump.insert(soundDump.end(), stepMix.begin(), stepMix.end());
        }
        else
        {
          // Nothing is mixing, so the queue would otherwise grow for the whole
          // run.
          runtime.soundEngine().drainPendingKeyOns();
        }
        ++frameIndex;
      }
      if (!config.soundDumpPath.empty() &&
          orphen::harness::writeStereoWav(config.soundDumpPath, soundDump,
                                          static_cast<int>(orphen::ported::sound::kSpuBaseSampleRate)))
      {
        std::cout << "[snd] wrote " << config.soundDumpPath << " ("
                  << soundDump.size() / 2 << " frames)\n";
      }
      runtime.printExitReports();
      const bool scenarioPassed = runtime.finishScenario();
      const bool scriptPassed = !script.has_value() || script->finish();
      return scenarioPassed && scriptPassed ? 0 : 1;
    }

    // 4:3, the shape the game was displayed at. The 3D viewport letterboxes to
    // that aspect anyway, so this just avoids shipping default bars.
    orphen::port::SdlGlWindow window(
        {"Orphen Native Port Harness", config.windowWidth, config.windowHeight, config.vsync});
    // Heap, not stack -- see the note on the --load-only path above. This is
    // the one that overflowed: SDL and the GL driver need real headroom.
    const auto runtimeOwner = std::make_unique<orphen::port::PortRuntime>();
    orphen::port::PortRuntime &runtime = *runtimeOwner;

    runtime.initialize(config);

    // Sound. Windowed runs only -- a headless --frames run must not depend on an
    // audio device existing, and drains the queue itself instead. Capture runs
    // do open one, so the same command that checks a frame also exercises the
    // mixer; the audio thread cannot reach anything the capture compares.
    orphen::harness::AudioDevice audio;
    const auto openAudio = [&]
    {
      if (config.audio)
      {
        std::cout << (audio.open(&runtime.soundEngine())
                          ? "[snd] audio device open at 48 kHz\n"
                          : "[snd] no audio device; the port runs silent\n");
      }
    };
    openAudio();

    // FUN_002F1808's picture and sound. Not under --screenshot, which promises
    // one simulation step per presented frame; a film would present hundreds
    // with no step between them. The runtime logs the movie instead, and sets
    // the same flags either way.
    orphen::harness::MoviePlayer moviePlayer(window, audio);
    // Nor under a script, for the same reason; a live session is someone at
    // the window as well, and gets its films.
    const auto connectMovies = [&]
    {
      if (config.movies && config.screenshotPath.empty() && (!script.has_value() || live))
      {
        runtime.setMovieHost([&moviePlayer](const orphen::port::MovieRequest &request)
                             { return moviePlayer.play(request); });
      }
    };
    connectMovies();

    // --story-map, F6 and the SCENE menu. The game stands still under it, and
    // a click starts it over at that moment.
    orphen::harness::StoryMap storyMap;
    if (config.storyPosition.has_value())
    {
      storyMap.startAt(*config.storyPosition);
    }
    const auto startAtMoment = [&](orphen::harness::StoryPosition position)
    {
      const auto next = configForMoment(config, position);
      audio.close();
      restartRuntime(runtime, next);
      connectMovies();
      openAudio();
      storyMap.startAt(position);
    };
    const auto openStoryMap = [&]
    {
      if (config.discRoot.empty())
      {
        std::cout << "[story] the map needs --disc-root to load scenes from\n";
        return;
      }
      storyMap.setOpen(true);
    };
    if (config.storyMap)
    {
      openStoryMap();
    }

    // The original is a 60 Hz title and every ported constant is per-frame, so
    // the simulation runs on a fixed step decoupled from the render rate. See
    // ported/original_frame_timing.h for how the original derives its own
    // timestep; on hardware that holds 60 fps it is exactly one step per frame.
    constexpr float kFixedStepSeconds = orphen::ported::kNominalFrameSeconds;
    constexpr int kMaxStepsPerFrame = 5;

    // Fast forward, the original's R2 debug skip. FUN_002000c0 runs its whole
    // vsync-wait block only while `DAT_003555db == 0 || (DAT_003555f4 & 2) == 0`,
    // so holding R2 with the cheat flag set drops both the wait and the present
    // and the simulation free-runs. Same idea here: keep calling update() with
    // render and swap skipped, which is the cheap half of a frame -- the
    // headless --frames path already proves update() does not need render().
    //
    // Two bounds the original does not need. Steps run against a wall-clock
    // budget rather than truly uncapped, so one press cannot stall event
    // polling; and a frame is still presented every so often, because a window
    // that goes black for ten seconds is worse to work with than one that
    // updates at 20 Hz while the scene sprints.
    constexpr float kFastForwardBudgetSeconds = 0.020f;
    constexpr int kMaxFastForwardSteps = 240;
    constexpr float kFastForwardPresentSeconds = 0.033f;

    auto previousTick = std::chrono::steady_clock::now();
    float accumulatedSeconds = 0.0f;
    bool running = true;
    LoopStats loopStats;
    const bool capturing = !config.screenshotPath.empty();
    // A script runs on the same schedule a capture does -- one simulation step
    // per pass of this loop, whatever the wall clock says -- so its frame
    // numbers mean what they mean headless. It counts steps rather than
    // rendered frames, because `render off` stops the second from moving.
    // A live session is only on that schedule while it is stepping: held it
    // runs nothing, and released it is an ordinary windowed run.
    const bool scripted = script.has_value();
    std::uint32_t scriptSteps = 0;
    // The front buffer shows the state the simulation is in. False after a
    // step that was not presented, which is when `screenshot` has to draw.
    bool bufferCurrent = false;
    orphen::harness::ControlHost scriptHost;
    scriptHost.screenshot = [&](const std::string &path)
    {
      if (!bufferCurrent)
      {
        window.beginFrame(0.025f, 0.03f, 0.035f);
        runtime.render(window.width(), window.height());
        window.swapBuffers();
        bufferCurrent = true;
      }
      return window.captureFramebuffer(path.c_str());
    };
    scriptHost.startAt = [&](orphen::harness::StoryPosition position)
    {
      startAtMoment(position);
      bufferCurrent = false;
    };
    std::uint32_t renderedFrames = 0;
    bool fastForwarding = false;
    auto fastForwardStart = previousTick;
    std::uint32_t fastForwardSteps = 0;
    auto lastPresentTick = previousTick;
    bool flyCameraStarted = false;
    bool flyCameraPlaced = false;
    std::string inspectorTitle;
    bool entitySelected = false;
    bool galleryOpened = false;
    bool galleryTypeSelected = false;
    std::optional<std::uint32_t> flyFirstFrame;
    std::size_t pixelClicks = 0;

    if (!config.vsync && window.swapInterval() != 0)
    {
      std::cout << "[render] --no-vsync was not honoured (swap interval "
                << window.swapInterval()
                << "). Windows composites windowed surfaces through the DWM, "
                   "which paces them to the refresh regardless; frame timings "
                   "at or near the refresh interval are measuring that wait.\n";
    }

    while (running)
    {
      const auto currentTick = std::chrono::steady_clock::now();
      const std::chrono::duration<float> delta = currentTick - previousTick;
      previousTick = currentTick;

      orphen::port::InputSnapshot input;
      window.pollEvents(input);

      if (input.quitRequested)
      {
        break;
      }

      // --pick-pixel's clicks, one a frame from two frames after the fly camera
      // came up: one frame to place the camera, one drawn from where it was
      // placed, whose matrices the first click is aimed through. Injected
      // here, so the routing below treats them as it would a real click. The
      // pointer stays on the last one, so a capture shows its hover.
      // The story map takes them too, once it has been drawn.
      if (pixelClicks < config.pickPixels.size() &&
          (storyMap.isOpen() ? renderedFrames >= 2
                             : flyFirstFrame.has_value() && renderedFrames >= *flyFirstFrame + 2))
      {
        const auto &click = config.pickPixels[pixelClicks++];
        input.probeRequested = true;
        input.probeX = click[0];
        input.probeY = click[1];
      }
      if (pixelClicks > 0)
      {
        input.pointerInWindow = true;
        input.pointerX = config.pickPixels[pixelClicks - 1][0];
        input.pointerY = config.pickPixels[pixelClicks - 1][1];
      }

      if (const auto scene = runtime.loadedScene(); scene.has_value())
      {
        storyMap.followScene(orphen::harness::sceneName(*scene));
      }
      const bool menuAsked = runtime.takeStoryMapRequest();
      if (storyMap.isOpen())
      {
        storyMap.setPointer(input.pointerInWindow, input.pointerX, input.pointerY);
        storyMap.scroll(input.storyMapScrollSteps);
        const auto picked = input.probeRequested ? storyMap.momentAt(input.probeX, input.probeY) : std::nullopt;
        if (picked.has_value())
        {
          // One frame that says so: the load holds the window for a moment.
          window.beginFrame(0.025f, 0.03f, 0.035f);
          runtime.render(window.width(), window.height());
          storyMap.draw(runtime.debugFont(), window.width(), window.height(), picked);
          window.swapBuffers();
          startAtMoment(*picked);
          storyMap.setOpen(false);
          accumulatedSeconds = 0.0f;
          previousTick = std::chrono::steady_clock::now();
        }
        else if (input.storyMapCloseRequested || input.toggleStoryMapRequested)
        {
          storyMap.setOpen(false);
        }
        // None of this frame's input is the game's.
        input = orphen::port::InputSnapshot{};
      }
      else if (menuAsked || input.toggleStoryMapRequested)
      {
        openStoryMap();
      }
      window.setStoryMapActive(storyMap.isOpen());

      // A click on the fly view's own UI -- the menu bar, an open menu, a panel,
      // the entity tree -- is the UI's, not a probe ray through it. Moved
      // before any step can see it.
      if (input.probeRequested && runtime.harnessUiCovers(input.probeX, input.probeY))
      {
        input.probeRequested = false;
        input.harnessUiClickRequested = true;
        input.harnessUiClickX = input.probeX;
        input.harnessUiClickY = input.probeY;
      }

      if (input.resetRequested)
      {
        runtime.reset();
        accumulatedSeconds = 0.0f;
      }

      // In screenshot mode the simulation advances exactly one step per
      // rendered frame regardless of wall clock. Otherwise the number of steps
      // depends on how fast the machine ran, and two builds would be
      // photographed at different points in the animation -- which would make
      // the comparison meaningless in precisely the case it is needed for.
      accumulatedSeconds = capturing ? kFixedStepSeconds : accumulatedSeconds + delta.count();

      // Drop simulation time rather than spiral after a stall (window drag,
      // breakpoint, scene load). The original degrades by stretching its own
      // timestep instead; we prefer to stay deterministic and skip.
      const float maxAccumulated = kFixedStepSeconds * static_cast<float>(kMaxStepsPerFrame);
      if (accumulatedSeconds > maxAccumulated)
      {
        accumulatedSeconds = maxAccumulated;
      }

      // Edge-triggered inputs must fire on exactly one simulation step even when
      // a render frame drives several. Held axes carry across every step.
      orphen::port::InputSnapshot stepInput = input;
      const auto consumeEdgeTriggered = [](orphen::port::InputSnapshot &stepped) {
        stepped.jumpRequested = false;
        // DAT_003555F6, the newly-pressed pad word. It was not being consumed,
        // so on a frame that ran several catch-up steps every edge-triggered
        // pad read -- the interaction probe, the camera's recentre, and now the
        // mapped-action ring the attack button goes through -- saw the same
        // press once per step. The original computes it as `held & ~previous`
        // once per tick, which can only be true on one of them.
        stepped.rawPressedPad = 0;
        stepped.captureSnapshotRequested = false;
        stepped.debugDamageKind = 0;
        stepped.debugHealRequested = false;
        stepped.toggleWireframeRequested = false;
        stepped.previousMapRequested = false;
        stepped.nextMapRequested = false;
        // These reach MapViewer::update, which flips a bool per step. A press
        // held across a multi-step frame used to land on whichever parity the
        // step count happened to have; fast forward runs dozens, so it has to
        // be exactly one.
        stepped.toggleDebugTextRequested = false;
        stepped.toggleDebugOverlayRequested = false;
        stepped.toggleSubprocDisplayRequested = false;
        stepped.probeRequested = false;
      };

      // The --press-* / --hold-* / --damage / --hold-stick flags, so a capture
      // run can reach what --frames can. Only meaningful on a fixed schedule,
      // where the frame number means something. Outside every --hold-stick
      // window the real stick or keyboard is left alone.
      const std::uint32_t scheduleFrame = (scripted ? scriptSteps : renderedFrames) + 1;
      orphen::harness::applyPadFlags(config, scheduleFrame, stepInput);
      orphen::harness::applyStickFlags(config, scheduleFrame, stepInput);
      if (config.debugOverlay && scheduleFrame == 1)
      {
        stepInput.toggleDebugOverlayRequested = true;
      }
      auto tick = orphen::harness::ControlTick::Free;
      if (scripted)
      {
        tick = script->beginFrame(runtime, stepInput, scriptHost);
        if (tick == orphen::harness::ControlTick::Done)
        {
          break;
        }
        if (tick == orphen::harness::ControlTick::Step)
        {
          accumulatedSeconds = kFixedStepSeconds;
        }
        else if (tick == orphen::harness::ControlTick::Idle)
        {
          // Held. The window is still polled and drawn, so the fly camera and
          // the inspector work on the frozen frame.
          accumulatedSeconds = 0.0f;
        }
      }

      if (storyMap.isOpen())
      {
        accumulatedSeconds = 0.0f;
      }

      // Never while capturing: --screenshot promises one step per frame at a
      // named frame number, and a held key must not be able to move it. Nor
      // while a script has the game.
      const bool fastForward =
          input.fastForwardHeld && !capturing && tick == orphen::harness::ControlTick::Free;
      if (fastForward != fastForwarding)
      {
        if (fastForward)
        {
          fastForwardStart = currentTick;
          fastForwardSteps = 0;
        }
        else
        {
          const float elapsed =
              std::chrono::duration<float>(currentTick - fastForwardStart).count();
          const float rate = elapsed > 0.0f ? static_cast<float>(fastForwardSteps) / elapsed : 0.0f;
          std::cout << "[ff] " << fastForwardSteps << " steps in " << std::fixed
                    << std::setprecision(2) << elapsed << " s (" << std::setprecision(1) << rate
                    << " steps/s, " << (rate * orphen::ported::kNominalFrameSeconds)
                    << "x)" << std::defaultfloat << '\n';
        }
        fastForwarding = fastForward;
        // The mixer still runs at 1x, so every cue the sprinting simulation
        // fires would key on over the top of the last one.
      }
      audio.setMuted(fastForward || storyMap.isOpen());
      audio.setVolume(runtime.outputVolume());

      const auto simStart = std::chrono::steady_clock::now();
      if (fastForward)
      {
        // Real time stops driving the step count here, so drop whatever the
        // accumulator was holding rather than paying it back on release.
        accumulatedSeconds = 0.0f;
        for (int step = 0; running && step < kMaxFastForwardSteps; ++step)
        {
          running = runtime.update(stepInput);
          ++loopStats.simSteps;
          ++fastForwardSteps;
          consumeEdgeTriggered(stepInput);
          // 'G' pressed into a fast-forward batch: stop here so the photograph
          // below is of the step the text describes and not 200 steps later.
          if (runtime.hasPendingSnapshotImage())
          {
            break;
          }
          if (std::chrono::duration<float>(std::chrono::steady_clock::now() - simStart).count() >=
              kFastForwardBudgetSeconds)
          {
            break;
          }
        }
      }
      else
      {
        while (running && accumulatedSeconds >= kFixedStepSeconds)
        {
          running = runtime.update(stepInput);
          accumulatedSeconds -= kFixedStepSeconds;
          ++loopStats.simSteps;
          consumeEdgeTriggered(stepInput);
          bufferCurrent = false;
          if (scripted)
          {
            ++scriptSteps;
            script->endFrame(runtime);
          }
        }
      }
      loopStats.simMicros += microsSince(simStart);

      // F1. On the frame's real delta, not the simulation's, so it flies the
      // same through fast forward, a stall, or a scene with no lead. Clamped
      // so a stall does not throw the camera across the map. After the steps,
      // so entering it snaps to the camera this frame is about to show.
      {
        orphen::port::InputSnapshot flyInput = input;
        if (config.flyCamera && !flyCameraStarted)
        {
          flyCameraStarted = true;
          flyInput.toggleFlyCameraRequested = !runtime.flyCameraActive();
        }
        if (runtime.flyCameraActive() && !flyFirstFrame.has_value())
        {
          flyFirstFrame = renderedFrames;
        }
        if (config.gallery && !galleryOpened && runtime.frameCount() >= config.galleryAt)
        {
          galleryOpened = true;
          runtime.setGalleryOpen(true);
        }
        if (galleryOpened && config.galleryType.has_value() && !galleryTypeSelected)
        {
          galleryTypeSelected = true;
          if (!runtime.selectGalleryType(*config.galleryType))
          {
            std::cout << "[gallery] type 0x" << std::hex << *config.galleryType << std::dec
                      << " is not on the shelf\n";
          }
        }
        runtime.updateFlyCamera(std::min(delta.count(), 0.1f), flyInput);
        if (config.flyCameraPose.has_value() && !flyCameraPlaced)
        {
          flyCameraPlaced = true;
          constexpr float kRadiansPerDegree = 3.14159265f / 180.0f;
          const auto &pose = *config.flyCameraPose;
          runtime.placeFlyCamera({pose[0], pose[1], pose[2]}, pose[3] * kRadiansPerDegree,
                                 pose[4] * kRadiansPerDegree);
        }
        if (config.selectEntity.has_value() && !entitySelected && runtime.flyCameraActive())
        {
          entitySelected = runtime.selectEntity(*config.selectEntity);
        }
        window.setFlyCameraActive(runtime.flyCameraActive());
        window.setTextEntryActive(runtime.harnessTextEntryActive());

        // The selected entity's inspector window, open exactly while there is
        // one to show.
        std::string title = runtime.entityInspectorTitle();
        if (title != inspectorTitle)
        {
          inspectorTitle = std::move(title);
          window.setInspectorWindowOpen(!inspectorTitle.empty(), inspectorTitle.c_str());
        }
      }

      // The swap is the expensive half to skip: with vsync on it blocks for the
      // rest of the refresh interval, which is exactly the wait the original
      // drops. Present on a timer instead so the window still moves.
      const bool present =
          !fastForward ||
          std::chrono::duration<float>(std::chrono::steady_clock::now() - lastPresentTick).count() >=
              kFastForwardPresentSeconds ||
          runtime.hasPendingSnapshotImage();
      // `render off`: the script is sprinting. A 'G' snapshot still gets its
      // photograph.
      const bool skipPresent =
          scripted && !script->renderEnabled() && !runtime.hasPendingSnapshotImage();
      if (skipPresent && tick == orphen::harness::ControlTick::Idle)
      {
        // Nothing to step and nothing to draw: do not spin on the socket.
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
      }
      if (present && !skipPresent)
      {
        const auto renderStart = std::chrono::steady_clock::now();
        window.beginFrame(0.025f, 0.03f, 0.035f);
        loopStats.clearMicros += microsSince(renderStart);
        for (std::uint32_t repeat = 0; repeat < config.rendersPerFrame; ++repeat)
        {
          runtime.render(window.width(), window.height());
        }
        if (storyMap.isOpen())
        {
          storyMap.draw(runtime.debugFont(), window.width(), window.height());
        }
        loopStats.renderMicros += microsSince(renderStart);

        const auto swapStart = std::chrono::steady_clock::now();
        window.swapBuffers();
        loopStats.swapMicros += microsSince(swapStart);

        // After the main swap, so its wait for the refresh covers both.
        if (window.inspectorWindowOpen())
        {
          window.beginInspectorFrame(0.06f, 0.07f, 0.08f);
          runtime.renderEntityInspector(window.inspectorWidth(), window.inspectorHeight());
          window.endInspectorFrame();
        }
        ++loopStats.displayedFrames;
        lastPresentTick = std::chrono::steady_clock::now();

        ++renderedFrames;
        bufferCurrent = true;
      }

      // 'G' during play. The runtime has already written the text; photograph
      // the frame it describes, after the swap so the buffer still holds it.
      if (std::string snapshotImage = runtime.consumePendingSnapshotImagePath();
          !snapshotImage.empty())
      {
        const bool wrote = window.captureFramebuffer(snapshotImage.c_str());
        std::cout << (wrote ? "[snapshot] wrote " : "[snapshot] FAILED to write ") << snapshotImage
                  << '\n';
      }

      if (capturing && renderedFrames >= config.screenshotFrame)
      {
        const bool wrote = window.captureFramebuffer(config.screenshotPath.c_str());
        std::cout << (wrote ? "[screenshot] wrote " : "[screenshot] FAILED to write ")
                  << config.screenshotPath << " at frame " << renderedFrames << '\n';
        if (window.inspectorWindowOpen())
        {
          std::filesystem::path inspectorPath(config.screenshotPath);
          inspectorPath.replace_filename(inspectorPath.stem().string() + "-inspector" +
                                         inspectorPath.extension().string());
          const bool wroteInspector = window.captureInspector(inspectorPath.string().c_str());
          std::cout << (wroteInspector ? "[screenshot] wrote " : "[screenshot] FAILED to write ")
                    << inspectorPath.string() << '\n';
        }
        break;
      }

      if (runtime.frameStatsEnabled() && runtime.frameStats().frames >= kFrameStatsWindow)
      {
        printFrameStats(loopStats, runtime.frameStats());
        loopStats = LoopStats{};
        runtime.frameStats() = orphen::harness::RenderStats{};
      }
    }

    // The headless and --load-only paths already do this. The windowed one did
    // not, so any report asked for interactively was collected and silently
    // dropped -- which matters most for the reports that can only be filled
    // from render(), since headless never calls it.
    runtime.printExitReports();
    const bool scenarioPassed = runtime.finishScenario();
    const bool scriptPassed = !script.has_value() || script->finish();
    return scenarioPassed && scriptPassed ? 0 : 1;
  }
  catch (const std::exception &error)
  {
    std::cerr << "orphen_port failed: " << error.what() << '\n';
    return 1;
  }
}
