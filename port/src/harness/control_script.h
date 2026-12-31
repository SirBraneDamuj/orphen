#pragma once

// --script <file>: drive a run with commands instead of frame numbers.
//
// The --press-* / --hold-* / --set-* flags all key on a frame number that has
// to be known before the run starts, which for anything behind a cutscene means
// guessing, running, reading the report and guessing again. A script waits for
// the state instead:
//
//   run_until lead state != 10 max 6000   # the opening cutscene lets go
//   place 0 12.5 -3.0 0.0
//   step 2
//   press cross
//   run_until flag 401 == 1 max 600
//   print entities
//
// Harness input, not game code, and the same rule as --scenario applies: a
// script may press the pad and set a starting condition, and the commands that
// do more than that (`set`, `place`, `arm_stream`, `damage`) are the existing
// probe flags under another name -- each still prints that it is a probe.
//
// A run stays deterministic: commands execute between simulation steps, the
// game only advances on `step` and `run_until`, and nothing here reads a clock.
//
// One command per line, `#` to end of line is a comment. Numbers take a 0x
// prefix for hex.
//
//   step [N]                   run N frames (default 1)
//   run_until <cond> [max N]   run until <cond> holds, checked after each
//                              frame; the script FAILS and stops if it has not
//                              held after N frames (default 18000). Already
//                              true costs no frames.
//   expect <cond>              PASS/FAIL line now; a FAIL fails the run
//   print <subject>            one value, e.g. `print lead state`
//   print entities             one line per live pool slot
//   print hitboxes             the attack boxes the last frame tested, and whose
//
//   press <button> [N]         pressed edge on the next frame, held N frames
//                              (default 1), then let go
//   hold <button>              the same, held until `release`
//   release <button> | all
//   stick <radians> [mag]      hold the movement stick, the angle --hold-stick
//                              takes; mag is the original's 0..128 (default
//                              128, above 100 is a run)
//   stick off
//
//   set flag <id>              --set-event-flag, now
//   set work <index> <value>   --set-work, now
//   set spell <cell> <item>   put a spell in the loadout: cell is character row
//                              (Orphen 0, Sephy 3) * 3 + slot. Before the
//                              battle builds its party, which reads it then
//   set hp <who> <n>           --enemy-hp, now (<who> is lead or slot:N)
//   strike slot:N <n> [flags]  leave <n> damage on it (+0xBE; 0xFFFF is a
//                              guarded hit) with the hit flags (+0xC2), for
//                              the enemy's own code to take next frame
//   order slot:N <action>      hand a battle enemy its next action (record +0x0E,
//                              what the battle AI writes), e.g. to see one move
//   place <slot> <x> <z> <h>   --place-slot from now on: +0x20, +0x24, +0x28
//   unplace <slot>
//   arm_stream <offset>        --arm-stream, now
//   damage [kind]              --damage on the next frame (kind 1..5, default 2)
//   snapshot                   the 'G' diagnostic snapshot on the next frame
//   route <route>:<moment>     start the game over at a story moment, as a
//                              click on the story map does
//
//   screenshot <path>          photograph the state as it stands. A script
//                              holding one opens a window; without one the
//                              run is headless.
//   render on | off            windowed only: stop drawing between steps to
//                              sprint. Screen-feedback effects (the 0xC8 smear)
//                              read the previous picture, so leave it on for
//                              the stretch a capture depends on.
//
// Live, over --control-port (harness/control_server.h), the same commands
// arrive one at a time, each answered with what it printed, and three more
// exist: `pause`, `resume` and `quit`.
//
// <button>   triangle circle cross square up right down left start select
//            l1 r1 l2 r2 l3 r3
// <cond>     <subject> <op> <n>
// <subject>  <who> <field> | flag <id> | work <index> | frame | mode
//            | scene_section | scene_entry
//            | camera_x | camera_z | camera_height  (the eye, before the
//              0.4 the view build adds)
// <who>      lead, slot:N, type:N (any live entity of that type: a condition
//            holds when one of them satisfies it)
// <field>    hp maxhp state anim action type x z height facing
//            (x z height are +0x20 +0x24 +0x28, the order --actor-report
//            prints and `place` takes)
// <op>       == != < <= > >=

#include "harness/battle_scenario.h"
#include "harness/story_routes.h"
#include "runtime/input_state.h"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace orphen::port
{
  class PortRuntime;
  struct PortRuntimeConfig;
} // namespace orphen::port

namespace orphen::harness
{
  class ControlServer;

  enum class ControlField
  {
    Hp,
    MaxHp,
    State,
    Anim,
    Action,
    Type,
    X,
    Z,
    Height,
    Facing,
  };

  struct ControlSubject
  {
    enum class Kind
    {
      Entity, // target + field
      Flag,   // index
      Work,   // index
      Frame,
      Mode,
      SceneSection,
      CameraX,
      CameraZ,
      CameraHeight,
      SceneEntry,
    };
    Kind kind = Kind::Frame;
    ScenarioTarget target;
    ControlField field = ControlField::State;
    std::uint32_t index = 0;
  };

  struct ControlCondition
  {
    ControlSubject subject;
    ScenarioOp op = ScenarioOp::Eq;
    double value = 0.0;
  };

  struct ControlCommand
  {
    enum class Kind
    {
      Step,
      RunUntil,
      Expect,
      Print,
      PrintEntities,
      PrintHitboxes,
      Press,
      Hold,
      Release,
      ReleaseAll,
      Stick,
      StickOff,
      SetFlag,
      SetWork,
      SetSpell,
      SetHp,
      Strike,
      Order,
      Place,
      Unplace,
      ArmStream,
      Damage,
      Snapshot,
      Screenshot,
      Route,
      Render,
    };
    Kind kind = Kind::Step;
    int line = 0;
    std::string text; // the line as written, for the log
    std::uint32_t count = 0;      // Step frames, RunUntil max, Press frames
    ControlCondition condition;   // RunUntil, Expect; .subject for Print
    std::uint16_t padBit = 0;     // Press, Hold, Release
    float values[3]{};            // Stick angle/magnitude; Place x/z/height
    std::uint32_t index = 0;      // flag id, work index, slot, stream offset, damage kind
    std::uint32_t value = 0;      // work value, hp
    bool on = false;              // Render
    std::string path;             // Screenshot
    StoryPosition story;          // Route
  };

  // What a script needs from the loop that is running it.
  struct ControlHost
  {
    // Photograph the current state. Empty in a headless run.
    std::function<bool(const std::string &path)> screenshot;
    // Rebuild the runtime, in place, at a story moment.
    std::function<void(StoryPosition position)> startAt;
  };

  // What the frame loop should do with this pass.
  enum class ControlTick
  {
    Step, // run exactly one simulation step, with the input as filled in
    Idle, // held, and nothing asked for: run no step
    Free, // live and not held: run as if no script were here
    Done, // the script is over, or the client said quit
  };

  class ControlScript
  {
  public:
    ControlScript();
    ~ControlScript();
    ControlScript(ControlScript &&) noexcept;
    ControlScript &operator=(ControlScript &&) noexcept;

    // Throws std::runtime_error naming the file and line on a bad command.
    static ControlScript load(const std::filesystem::path &path);

    // The script holds a `screenshot`, so the run needs a GL context.
    bool needsWindow() const { return needsWindow_; }
    bool renderEnabled() const { return renderEnabled_; }

    // --control-port: once the commands already loaded (if any) have run, take
    // more from this server. `blocking` is the headless case, where waiting on
    // the socket is all there is to do; a windowed run polls instead, and
    // unless `paused` starts out free-running. `logPath`, when not empty, gets
    // every command accepted, as a script that replays the session.
    void goLive(std::unique_ptr<ControlServer> server, bool blocking, bool paused,
                const std::string &logPath);
    bool live() const { return server_ != nullptr; }

    // Runs every command up to the next one that takes a frame, then ORs the
    // script's pad onto `input` for that frame.
    ControlTick beginFrame(orphen::port::PortRuntime &runtime, orphen::port::InputSnapshot &input,
                           const ControlHost &host);
    // After the frame's update: counts the step and tests a pending run_until.
    void endFrame(const orphen::port::PortRuntime &runtime);

    // Prints the total. False when an expect or a run_until failed, or the
    // script did not reach its last line.
    bool finish() const;

  private:
    bool runImmediate(const ControlCommand &command, orphen::port::PortRuntime &runtime,
                      const ControlHost &host);
    void applyPad(orphen::port::InputSnapshot &input);
    void completeCommand();
    bool takeLiveLine(const orphen::port::PortRuntime &runtime, ControlTick &result);

    // Live half. Commands the client sends are appended to commands_ and run
    // by the same code a file's are; liveFrom_ is where they start.
    std::unique_ptr<ControlServer> server_;
    std::size_t liveFrom_ = static_cast<std::size_t>(-1);
    bool blocking_ = false;
    bool paused_ = true;
    std::uint32_t idleMilliseconds_ = 0;
    std::ofstream log_;
    // The command now running has failed; read by completeCommand.
    bool fail_ = false;

    std::string path_;
    std::vector<ControlCommand> commands_;
    std::size_t cursor_ = 0;
    bool needsWindow_ = false;
    bool renderEnabled_ = true;
    bool aborted_ = false;

    // The command currently spending frames.
    bool waiting_ = false;
    std::uint32_t waitFrames_ = 0; // frames run under it so far

    // Pad state carried between frames.
    std::uint16_t held_ = 0;        // down until released
    std::uint16_t pressEdge_ = 0;   // newly pressed on the next frame
    struct TimedPress
    {
      std::uint16_t bit = 0;
      std::uint32_t framesLeft = 0;
    };
    std::vector<TimedPress> timed_;
    // Unset until the script first touches the stick, so a script that never
    // does leaves --hold-stick (or a real pad) alone.
    std::optional<std::pair<float, float>> stick_; // angle, magnitude; magnitude 0 is "off"
    int damageKind_ = 0;
    bool snapshot_ = false;

    std::uint32_t expectations_ = 0;
    std::uint32_t expectFailures_ = 0;
    std::uint32_t failures_ = 0; // those, plus a run_until or screenshot that failed
  };

  // The --press-* / --hold-* / --damage flags for one 1-based frame, ORed onto
  // `input`. Both frame loops call this; they used to carry a copy each, and
  // the copies had already drifted once (a capture run took --hold-* and never
  // pressed anything).
  void applyPadFlags(const orphen::port::PortRuntimeConfig &config, std::uint32_t frame,
                     orphen::port::InputSnapshot &input);
  // --hold-stick for one frame. False when no window covers it, in which case
  // `input` is untouched.
  bool applyStickFlags(const orphen::port::PortRuntimeConfig &config, std::uint32_t frame,
                       orphen::port::InputSnapshot &input);
  // The stick held at an angle, with the direction bits FUN_0023B5D8 keeps
  // beside the pad word and their newly-pressed edge.
  void holdStick(orphen::port::InputSnapshot &input, float angle, float magnitude);
  void releaseStick(orphen::port::InputSnapshot &input);

} // namespace orphen::harness
