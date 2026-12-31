#include "harness/control_script.h"

#include "ported/entity/original_hit_test.h"

#include "harness/control_server.h"
#include "ported/input/original_analog_stick.h"
#include "runtime/port_runtime.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>

namespace orphen::harness
{
  namespace
  {
    constexpr std::uint32_t kDefaultRunUntilFrames = 18000;

    using Words = std::vector<std::string>;

    [[noreturn]] void fail(const std::filesystem::path &path, int line, const std::string &why)
    {
      throw std::runtime_error("--script " + path.string() + ":" + std::to_string(line) + ": " + why);
    }

    double parseNumber(const std::filesystem::path &path, int line, const std::string &text)
    {
      try
      {
        std::size_t used = 0;
        // Integers first, so 0x prefixes work; anything else is a float.
        const long long whole = std::stoll(text, &used, 0);
        if (used == text.size())
        {
          return static_cast<double>(whole);
        }
        const double value = std::stod(text, &used);
        if (used == text.size())
        {
          return value;
        }
      }
      catch (const std::logic_error &)
      {
      }
      fail(path, line, "not a number: " + text);
    }

    std::uint32_t parseUnsigned(const std::filesystem::path &path, int line, const std::string &text)
    {
      const double value = parseNumber(path, line, text);
      if (value < 0.0 || value != std::floor(value))
      {
        fail(path, line, "expected a non-negative whole number, got " + text);
      }
      return static_cast<std::uint32_t>(value);
    }

    ScenarioTarget parseTarget(const std::filesystem::path &path, int line, const std::string &text)
    {
      ScenarioTarget target;
      if (text == "lead")
      {
        return target;
      }
      const std::size_t colon = text.find(':');
      const std::string kind = text.substr(0, colon);
      if (colon == std::string::npos || (kind != "slot" && kind != "type"))
      {
        fail(path, line, "expected lead, slot:N or type:N, got " + text);
      }
      target.kind = kind == "slot" ? ScenarioTarget::Kind::Slot : ScenarioTarget::Kind::AnyOfType;
      target.value = static_cast<int>(parseNumber(path, line, text.substr(colon + 1)));
      return target;
    }

    bool isTarget(const std::string &text)
    {
      return text == "lead" || text.rfind("slot:", 0) == 0 || text.rfind("type:", 0) == 0;
    }

    ControlField parseField(const std::filesystem::path &path, int line, const std::string &text)
    {
      static const struct { const char *name; ControlField field; } kFields[] = {
          {"hp", ControlField::Hp},         {"maxhp", ControlField::MaxHp},
          {"state", ControlField::State},   {"anim", ControlField::Anim},
          {"action", ControlField::Action}, {"type", ControlField::Type},
          {"x", ControlField::X},           {"z", ControlField::Z},
          {"height", ControlField::Height}, {"facing", ControlField::Facing}};
      for (const auto &entry : kFields)
      {
        if (text == entry.name)
        {
          return entry.field;
        }
      }
      fail(path, line, "unknown field " + text);
    }

    ScenarioOp parseOp(const std::filesystem::path &path, int line, const std::string &text)
    {
      if (text == "==") return ScenarioOp::Eq;
      if (text == "!=") return ScenarioOp::Ne;
      if (text == "<") return ScenarioOp::Lt;
      if (text == "<=") return ScenarioOp::Le;
      if (text == ">") return ScenarioOp::Gt;
      if (text == ">=") return ScenarioOp::Ge;
      fail(path, line, "unknown comparison " + text);
    }

    // The raw pad word as FUN_0023B5D8 leaves it: pad byte 3 low, byte 2 high.
    std::uint16_t parseButton(const std::filesystem::path &path, int line, const std::string &text)
    {
      static const struct { const char *name; std::uint16_t bit; } kButtons[] = {
          {"l2", 0x0001},     {"r2", 0x0002},    {"l1", 0x0004},     {"r1", 0x0008},
          {"triangle", 0x0010}, {"circle", 0x0020}, {"cross", 0x0040}, {"square", 0x0080},
          {"select", 0x0100}, {"l3", 0x0200},    {"r3", 0x0400},     {"start", 0x0800},
          {"up", 0x1000},     {"right", 0x2000}, {"down", 0x4000},   {"left", 0x8000}};
      for (const auto &entry : kButtons)
      {
        if (text == entry.name)
        {
          return entry.bit;
        }
      }
      fail(path, line, "unknown button " + text);
    }

    // Consumes the words of one subject starting at `at`, and moves `at` past it.
    ControlSubject parseSubject(const std::filesystem::path &path, int line, const Words &word,
                                std::size_t &at)
    {
      ControlSubject subject;
      if (at >= word.size())
      {
        fail(path, line, "expected a subject (lead state, flag 401, work 1, frame, ...)");
      }
      const std::string &first = word[at];
      const auto needOperand = [&]() -> const std::string & {
        if (at + 1 >= word.size())
        {
          fail(path, line, first + " needs an operand");
        }
        return word[at + 1];
      };
      if (isTarget(first))
      {
        subject.kind = ControlSubject::Kind::Entity;
        subject.target = parseTarget(path, line, first);
        subject.field = parseField(path, line, needOperand());
        at += 2;
      }
      else if (first == "flag" || first == "work")
      {
        subject.kind = first == "flag" ? ControlSubject::Kind::Flag : ControlSubject::Kind::Work;
        subject.index = parseUnsigned(path, line, needOperand());
        at += 2;
      }
      else if (first == "frame" || first == "mode" || first == "scene_section" || first == "scene_entry")
      {
        subject.kind = first == "frame"           ? ControlSubject::Kind::Frame
                       : first == "mode"          ? ControlSubject::Kind::Mode
                       : first == "scene_section" ? ControlSubject::Kind::SceneSection
                                                  : ControlSubject::Kind::SceneEntry;
        at += 1;
      }
      else if (first == "camera_x" || first == "camera_z" || first == "camera_height")
      {
        subject.kind = first == "camera_x"   ? ControlSubject::Kind::CameraX
                       : first == "camera_z" ? ControlSubject::Kind::CameraZ
                                             : ControlSubject::Kind::CameraHeight;
        at += 1;
      }
      else
      {
        fail(path, line, "unknown subject " + first);
      }
      return subject;
    }

    ControlCondition parseCondition(const std::filesystem::path &path, int line, const Words &word,
                                    std::size_t &at)
    {
      ControlCondition condition;
      condition.subject = parseSubject(path, line, word, at);
      if (at + 1 >= word.size())
      {
        fail(path, line, "expected <op> <n> after the subject");
      }
      condition.op = parseOp(path, line, word[at]);
      condition.value = parseNumber(path, line, word[at + 1]);
      at += 2;
      return condition;
    }

    bool compare(double lhs, ScenarioOp op, double rhs)
    {
      switch (op)
      {
      case ScenarioOp::Eq: return lhs == rhs;
      case ScenarioOp::Ne: return lhs != rhs;
      case ScenarioOp::Lt: return lhs < rhs;
      case ScenarioOp::Le: return lhs <= rhs;
      case ScenarioOp::Gt: return lhs > rhs;
      case ScenarioOp::Ge: return lhs >= rhs;
      }
      return false;
    }

    // True when any value the subject currently has satisfies the condition.
    // No value at all -- a free slot, no entity of that type -- is false.
    bool holds(const ControlCondition &condition, const orphen::port::PortRuntime &runtime)
    {
      for (const double value : runtime.controlValues(condition.subject))
      {
        if (compare(value, condition.op, condition.value))
        {
          return true;
        }
      }
      return false;
    }

    std::string describeValues(const ControlSubject &subject, const orphen::port::PortRuntime &runtime)
    {
      const std::vector<double> values = runtime.controlValues(subject);
      if (values.empty())
      {
        return "(none)";
      }
      std::ostringstream out;
      for (std::size_t index = 0; index < values.size(); ++index)
      {
        out << (index == 0 ? "" : " ") << values[index];
      }
      return out.str();
    }

    std::ostream &log(const orphen::port::PortRuntime &runtime)
    {
      return std::cout << "[script] f=" << runtime.frameCount() << ' ';
    }

    // One command from its words. Throws naming `path` and `line`.
    ControlCommand parseCommand(const std::filesystem::path &path, int line, const Words &word)
    {
      ControlCommand command;
      command.line = line;
      for (const std::string &one : word)
      {
        command.text += (command.text.empty() ? "" : " ") + one;
      }
      const std::string &verb = word[0];
      const auto arity = [&](std::size_t low, std::size_t high, const char *usage) {
        if (word.size() < low || word.size() > high)
        {
          fail(path, line, std::string("usage: ") + usage);
        }
      };
      using Kind = ControlCommand::Kind;
      if (verb == "step")
      {
        arity(1, 2, "step [N]");
        command.kind = Kind::Step;
        command.count = word.size() == 2 ? parseUnsigned(path, line, word[1]) : 1;
      }
      else if (verb == "run_until" || verb == "expect")
      {
        command.kind = verb == "expect" ? Kind::Expect : Kind::RunUntil;
        std::size_t at = 1;
        command.condition = parseCondition(path, line, word, at);
        command.count = kDefaultRunUntilFrames;
        if (command.kind == Kind::RunUntil && at + 2 == word.size() && word[at] == "max")
        {
          command.count = parseUnsigned(path, line, word[at + 1]);
          at += 2;
        }
        if (at != word.size())
        {
          fail(path, line, "unexpected " + word[at]);
        }
      }
      else if (verb == "print")
      {
        if (word.size() == 2 && word[1] == "entities")
        {
          command.kind = Kind::PrintEntities;
        }
        else if (word.size() == 2 && word[1] == "hitboxes")
        {
          command.kind = Kind::PrintHitboxes;
        }
        else
        {
          command.kind = Kind::Print;
          std::size_t at = 1;
          command.condition.subject = parseSubject(path, line, word, at);
          if (at != word.size())
          {
            fail(path, line, "unexpected " + word[at]);
          }
        }
      }
      else if (verb == "press")
      {
        arity(2, 3, "press <button> [frames]");
        command.kind = Kind::Press;
        command.padBit = parseButton(path, line, word[1]);
        command.count = word.size() == 3 ? parseUnsigned(path, line, word[2]) : 1;
        if (command.count == 0)
        {
          fail(path, line, "press needs at least one frame");
        }
      }
      else if (verb == "hold")
      {
        arity(2, 2, "hold <button>");
        command.kind = Kind::Hold;
        command.padBit = parseButton(path, line, word[1]);
      }
      else if (verb == "release")
      {
        arity(2, 2, "release <button> | all");
        command.kind = word[1] == "all" ? Kind::ReleaseAll : Kind::Release;
        if (command.kind == Kind::Release)
        {
          command.padBit = parseButton(path, line, word[1]);
        }
      }
      else if (verb == "stick")
      {
        arity(2, 3, "stick <radians> [magnitude] | stick off");
        if (word[1] == "off")
        {
          arity(2, 2, "stick off");
          command.kind = Kind::StickOff;
        }
        else
        {
          command.kind = Kind::Stick;
          command.values[0] = static_cast<float>(parseNumber(path, line, word[1]));
          command.values[1] =
              word.size() == 3 ? static_cast<float>(parseNumber(path, line, word[2])) : 128.0f;
        }
      }
      else if (verb == "set")
      {
        if (word.size() == 3 && word[1] == "flag")
        {
          command.kind = Kind::SetFlag;
          command.index = parseUnsigned(path, line, word[2]);
        }
        else if (word.size() == 4 && word[1] == "work")
        {
          command.kind = Kind::SetWork;
          command.index = parseUnsigned(path, line, word[2]);
          command.value = parseUnsigned(path, line, word[3]);
        }
        else if (word.size() == 4 && word[1] == "spell")
        {
          command.kind = Kind::SetSpell;
          command.index = parseUnsigned(path, line, word[2]);
          command.value = parseUnsigned(path, line, word[3]);
        }
        else if (word.size() == 4 && word[1] == "hp")
        {
          command.kind = Kind::SetHp;
          command.condition.subject.target = parseTarget(path, line, word[2]);
          if (command.condition.subject.target.kind == ScenarioTarget::Kind::AnyOfType)
          {
            fail(path, line, "set hp takes lead or slot:N");
          }
          command.value = parseUnsigned(path, line, word[3]);
        }
        else
        {
          fail(path, line, "usage: set flag <id> | set work <index> <value> | set spell <cell> <item> | set hp <who> <n>");
        }
      }
      else if (verb == "strike")
      {
        arity(3, 4, "strike slot:N <damage> [flags]");
        command.kind = Kind::Strike;
        command.condition.subject.target = parseTarget(path, line, word[1]);
        if (command.condition.subject.target.kind != ScenarioTarget::Kind::Slot)
        {
          fail(path, line, "strike takes slot:N");
        }
        command.value = parseUnsigned(path, line, word[2]);
        command.index = word.size() == 4 ? parseUnsigned(path, line, word[3]) : 0;
      }
      else if (verb == "order")
      {
        arity(3, 3, "order slot:N <action>");
        command.kind = Kind::Order;
        command.condition.subject.target = parseTarget(path, line, word[1]);
        if (command.condition.subject.target.kind != ScenarioTarget::Kind::Slot)
        {
          fail(path, line, "order takes slot:N");
        }
        command.value = parseUnsigned(path, line, word[2]);
      }
      else if (verb == "place")
      {
        arity(5, 5, "place <slot> <x> <z> <height>");
        command.kind = Kind::Place;
        command.index = parseUnsigned(path, line, word[1]);
        for (int axis = 0; axis < 3; ++axis)
        {
          command.values[axis] = static_cast<float>(parseNumber(path, line, word[2 + axis]));
        }
      }
      else if (verb == "unplace")
      {
        arity(2, 2, "unplace <slot>");
        command.kind = Kind::Unplace;
        command.index = parseUnsigned(path, line, word[1]);
      }
      else if (verb == "arm_stream")
      {
        arity(2, 2, "arm_stream <offset>");
        command.kind = Kind::ArmStream;
        // A stream offset is always quoted in hex, with or without the prefix.
        try
        {
          std::size_t used = 0;
          command.index = static_cast<std::uint32_t>(std::stoul(word[1], &used, 16));
          if (used != word[1].size())
          {
            fail(path, line, "not a hex offset: " + word[1]);
          }
        }
        catch (const std::logic_error &)
        {
          fail(path, line, "not a hex offset: " + word[1]);
        }
      }
      else if (verb == "damage")
      {
        arity(1, 2, "damage [kind]");
        command.kind = Kind::Damage;
        command.index = word.size() == 2 ? parseUnsigned(path, line, word[1]) : 2;
        if (command.index < 1 || command.index > 5)
        {
          fail(path, line, "damage kind is 1..5");
        }
      }
      else if (verb == "snapshot")
      {
        arity(1, 1, "snapshot");
        command.kind = Kind::Snapshot;
      }
      else if (verb == "screenshot")
      {
        arity(2, 2, "screenshot <path>");
        command.kind = Kind::Screenshot;
        command.path = word[1];
      }
      else if (verb == "route")
      {
        arity(2, 2, "route <route>:<moment>");
        command.kind = Kind::Route;
        try
        {
          command.story = resolveStoryStart(word[1], std::nullopt).at;
        }
        catch (const std::exception &error)
        {
          fail(path, line, error.what());
        }
      }
      else if (verb == "render")
      {
        arity(2, 2, "render on | off");
        if (word[1] != "on" && word[1] != "off")
        {
          fail(path, line, "usage: render on | off");
        }
        command.kind = Kind::Render;
        command.on = word[1] == "on";
      }
      else
      {
        fail(path, line, "unknown command " + verb);
      }
      return command;
    }

    Words splitWords(const std::string &raw)
    {
      std::istringstream words(raw.substr(0, raw.find('#')));
      Words word;
      for (std::string one; words >> one;)
      {
        word.push_back(one);
      }
      return word;
    }
  } // namespace

  ControlScript::ControlScript() = default;
  ControlScript::~ControlScript() = default;
  ControlScript::ControlScript(ControlScript &&) noexcept = default;
  ControlScript &ControlScript::operator=(ControlScript &&) noexcept = default;

  ControlScript ControlScript::load(const std::filesystem::path &path)
  {
    std::ifstream in(path);
    if (!in)
    {
      throw std::runtime_error("--script: cannot open " + path.string());
    }
    ControlScript script;
    script.path_ = path.string();
    std::string raw;
    int line = 0;
    while (std::getline(in, raw))
    {
      ++line;
      const Words word = splitWords(raw);
      if (word.empty())
      {
        continue;
      }
      ControlCommand command = parseCommand(path, line, word);
      script.needsWindow_ = script.needsWindow_ || command.kind == ControlCommand::Kind::Screenshot;
      script.commands_.push_back(std::move(command));
    }
    return script;
  }

  bool ControlScript::runImmediate(const ControlCommand &command, orphen::port::PortRuntime &runtime,
                                   const ControlHost &host)
  {
    using Kind = ControlCommand::Kind;
    switch (command.kind)
    {
    case Kind::Expect:
    {
      const bool pass = holds(command.condition, runtime);
      if (cursor_ < liveFrom_)
      {
        ++expectations_;
        expectFailures_ += pass ? 0 : 1;
      }
      fail_ = fail_ || !pass;
      log(runtime) << (pass ? "PASS" : "FAIL") << " line " << command.line << ": " << command.text
                   << "  (is " << describeValues(command.condition.subject, runtime) << ")\n";
      return true;
    }
    case Kind::Print:
      log(runtime) << command.text.substr(6) << " = "
                   << describeValues(command.condition.subject, runtime) << '\n';
      return true;
    case Kind::PrintEntities:
      log(runtime) << "entities\n";
      runtime.controlPrintEntities();
      return true;
    case Kind::PrintHitboxes:
      log(runtime) << "hitboxes\n";
      for (const auto &box : orphen::ported::entity::hitDebugBoxes())
      {
        const auto &b = box.bounds;
        std::cout << "[script]   slot " << box.attackerSlot << " x " << b[0] << ".." << b[1] << " z "
                  << b[2] << ".." << b[3] << " height " << b[4] << ".." << b[5] << '\n';
      }
      return true;
    case Kind::Press:
      pressEdge_ |= command.padBit;
      std::erase_if(timed_, [&](const TimedPress &press) { return press.bit == command.padBit; });
      timed_.push_back({command.padBit, command.count});
      return true;
    case Kind::Hold:
      pressEdge_ |= static_cast<std::uint16_t>(command.padBit & ~held_);
      held_ |= command.padBit;
      return true;
    case Kind::Release:
      held_ &= static_cast<std::uint16_t>(~command.padBit);
      pressEdge_ &= static_cast<std::uint16_t>(~command.padBit);
      std::erase_if(timed_, [&](const TimedPress &press) { return press.bit == command.padBit; });
      return true;
    case Kind::ReleaseAll:
      held_ = 0;
      pressEdge_ = 0;
      timed_.clear();
      return true;
    case Kind::Stick:
      stick_ = std::pair<float, float>(command.values[0], command.values[1]);
      return true;
    case Kind::StickOff:
      stick_ = std::pair<float, float>(0.0f, 0.0f);
      return true;
    case Kind::SetFlag:
      runtime.controlSetEventFlag(command.index);
      return true;
    case Kind::SetWork:
      runtime.controlSetWork(command.index, command.value);
      return true;
    case Kind::SetSpell:
      runtime.controlSetSpell(command.index, command.value);
      return true;
    case Kind::SetHp:
      runtime.controlSetHp(command.condition.subject.target, command.value);
      return true;
    case Kind::Strike:
      runtime.controlStrike(static_cast<std::size_t>(command.condition.subject.target.value),
                            command.value, command.index);
      return true;
    case Kind::Order:
      runtime.controlOrder(static_cast<std::size_t>(command.condition.subject.target.value),
                           command.value);
      return true;
    case Kind::Place:
      runtime.controlPlace(static_cast<int>(command.index),
                           {command.values[0], command.values[1], command.values[2]});
      return true;
    case Kind::Unplace:
      runtime.controlUnplace(static_cast<int>(command.index));
      return true;
    case Kind::ArmStream:
      runtime.controlArmStream(command.index);
      return true;
    case Kind::Damage:
      damageKind_ = static_cast<int>(command.index);
      return true;
    case Kind::Snapshot:
      snapshot_ = true;
      return true;
    case Kind::Route:
      host.startAt(command.story);
      return true;
    case Kind::Screenshot:
    {
      if (!host.screenshot)
      {
        log(runtime) << "screenshot FAILED: this run has no window (drop --headless)\n";
        fail_ = true;
        return true;
      }
      const bool wrote = host.screenshot(command.path);
      log(runtime) << (wrote ? "screenshot wrote " : "screenshot FAILED to write ") << command.path
                   << '\n';
      fail_ = fail_ || !wrote;
      return true;
    }
    case Kind::Render:
      renderEnabled_ = command.on;
      return true;
    case Kind::Step:
    case Kind::RunUntil:
      break;
    }
    return false;
  }

  void ControlScript::goLive(std::unique_ptr<ControlServer> server, bool blocking, bool paused,
                             const std::string &logPath)
  {
    server_ = std::move(server);
    blocking_ = blocking;
    // A file part ahead of the live one runs first and leaves the game held.
    paused_ = paused || blocking || !commands_.empty();
    liveFrom_ = commands_.size();
    if (!logPath.empty())
    {
      log_.open(logPath, std::ios::trunc);
      if (!log_)
      {
        throw std::runtime_error("--control-log: cannot write " + logPath);
      }
      log_ << "# commands taken over --control-port; replay with --script\n";
      if (!paused_)
      {
        log_ << "# NOT REPLAYABLE: the session started free-running, so frame counts depend on\n"
                "# when each command arrived. Start with --paused or --headless for one that is.\n";
      }
    }
  }

  // A command has finished: count it, and answer the client if it was theirs.
  void ControlScript::completeCommand()
  {
    const bool live = cursor_ >= liveFrom_;
    if (fail_ && !live)
    {
      ++failures_;
    }
    if (live && server_ != nullptr)
    {
      server_->reply(!fail_);
    }
    if (live && log_.is_open())
    {
      // Written as what happened, so the log replays: a run_until that gave up
      // still ran its frames, and a replay must run them too without stopping
      // there the way a script's own failed run_until would.
      const ControlCommand &command = commands_[cursor_];
      if (!fail_)
      {
        log_ << command.text << std::endl;
      }
      else if (command.kind == ControlCommand::Kind::RunUntil)
      {
        log_ << "step " << waitFrames_ << "  # gave up: " << command.text << std::endl;
      }
      else
      {
        log_ << "# failed: " << command.text << std::endl;
      }
    }
    fail_ = false;
    ++cursor_;
  }

  // Takes one line from the client. True when the caller should keep going
  // round its loop; false with `result` set when it should return.
  bool ControlScript::takeLiveLine(const orphen::port::PortRuntime &runtime, ControlTick &result)
  {
    std::string line;
    // Held and headless there is nothing else to do, so wait on the socket.
    // Everywhere else the window still has to be serviced.
    const auto polled = server_->poll(line, blocking_ ? 500 : 0);
    if (polled == ControlServer::Poll::NoData)
    {
      if (blocking_)
      {
        // Nobody is driving a headless run but the client. One that never
        // arrives, or leaves, must not strand the process.
        idleMilliseconds_ += 500;
        if (!server_->everConnected() && idleMilliseconds_ >= 120000)
        {
          std::cout << "[control] no client in 120 s; exiting\n";
          result = ControlTick::Done;
          return false;
        }
        return true;
      }
      result = paused_ ? ControlTick::Idle : ControlTick::Free;
      return false;
    }
    if (polled == ControlServer::Poll::Closed)
    {
      if (blocking_)
      {
        result = ControlTick::Done;
        return false;
      }
      // A window someone may be playing in: give the game back.
      paused_ = false;
      return true;
    }

    idleMilliseconds_ = 0;
    server_->beginCapture();
    const Words word = splitWords(line);
    if (word.empty())
    {
      server_->reply(true);
      return true;
    }
    if (word.size() == 1 && (word[0] == "pause" || word[0] == "resume" || word[0] == "quit"))
    {
      if (word[0] == "resume" && blocking_)
      {
        std::cout << "[script] a headless run has nothing to resume to; it only moves on step and "
                     "run_until\n";
        server_->reply(false);
        return true;
      }
      if (word[0] != "quit")
      {
        paused_ = word[0] == "pause";
        if (log_.is_open() && !paused_)
        {
          log_ << "# resume at frame " << runtime.frameCount()
               << ": NOT REPLAYABLE from here, the game ran on the clock\n";
        }
      }
      log(runtime) << (word[0] == "quit" ? "quit" : paused_ ? "paused" : "resumed") << '\n';
      server_->reply(true);
      if (word[0] == "quit")
      {
        result = ControlTick::Done;
        return false;
      }
      return true;
    }
    try
    {
      commands_.push_back(parseCommand("<control>", static_cast<int>(commands_.size() + 1), word));
    }
    catch (const std::runtime_error &error)
    {
      std::cout << "[script] " << error.what() << '\n';
      server_->reply(false);
      return true;
    }
    return true;
  }

  ControlTick ControlScript::beginFrame(orphen::port::PortRuntime &runtime,
                                        orphen::port::InputSnapshot &input, const ControlHost &host)
  {
    while (!waiting_)
    {
      if (cursor_ >= commands_.size())
      {
        if (server_ == nullptr)
        {
          return ControlTick::Done;
        }
        ControlTick result = ControlTick::Done;
        if (!takeLiveLine(runtime, result))
        {
          if (result == ControlTick::Free)
          {
            applyPad(input);
          }
          return result;
        }
        continue;
      }
      if (aborted_)
      {
        return ControlTick::Done;
      }
      const ControlCommand &command = commands_[cursor_];
      if (runImmediate(command, runtime, host))
      {
        completeCommand();
        continue;
      }
      if (command.kind == ControlCommand::Kind::Step && command.count == 0)
      {
        completeCommand();
        continue;
      }
      if (command.kind == ControlCommand::Kind::RunUntil && holds(command.condition, runtime))
      {
        log(runtime) << "line " << command.line << ": " << command.text << " -- already true\n";
        completeCommand();
        continue;
      }
      // The game moves under the script's hand from here, and stays held
      // afterwards until someone says `resume`.
      paused_ = true;
      waiting_ = true;
      waitFrames_ = 0;
    }
    applyPad(input);
    return ControlTick::Step;
  }

  void ControlScript::applyPad(orphen::port::InputSnapshot &input)
  {
    std::uint16_t down = held_;
    for (const TimedPress &press : timed_)
    {
      down |= press.bit;
    }
    input.rawHeldPad = static_cast<std::uint16_t>(input.rawHeldPad | down);
    input.rawPressedPad = static_cast<std::uint16_t>(input.rawPressedPad | pressEdge_);
    pressEdge_ = 0;
    for (TimedPress &press : timed_)
    {
      --press.framesLeft;
    }
    std::erase_if(timed_, [](const TimedPress &press) { return press.framesLeft == 0; });

    if (stick_.has_value())
    {
      if (stick_->second > 0.0f)
      {
        holdStick(input, stick_->first, stick_->second);
      }
      else
      {
        releaseStick(input);
      }
    }
    if (damageKind_ != 0)
    {
      input.debugDamageKind = damageKind_;
      damageKind_ = 0;
    }
    if (snapshot_)
    {
      input.captureSnapshotRequested = true;
      snapshot_ = false;
    }
  }

  void ControlScript::endFrame(const orphen::port::PortRuntime &runtime)
  {
    if (!waiting_)
    {
      return;
    }
    ++waitFrames_;
    const ControlCommand &command = commands_[cursor_];
    const bool live = cursor_ >= liveFrom_;
    if (command.kind == ControlCommand::Kind::Step)
    {
      if (waitFrames_ >= command.count)
      {
        if (live)
        {
          log(runtime) << "stepped " << waitFrames_ << '\n';
        }
        waiting_ = false;
        completeCommand();
      }
      return;
    }
    if (holds(command.condition, runtime))
    {
      log(runtime) << "line " << command.line << ": " << command.text << " -- met after "
                   << waitFrames_ << " frames\n";
      waiting_ = false;
      completeCommand();
    }
    else if (waitFrames_ >= command.count)
    {
      log(runtime) << "FAIL line " << command.line << ": " << command.text << " -- not met after "
                   << waitFrames_ << " frames (is "
                   << describeValues(command.condition.subject, runtime) << ")"
                   << (live ? "\n" : "; stopping the script\n");
      waiting_ = false;
      fail_ = true;
      if (live)
      {
        // A client can read the reply and try something else.
        completeCommand();
      }
      else
      {
        ++failures_;
        fail_ = false;
        aborted_ = true;
      }
    }
  }

  bool ControlScript::finish() const
  {
    if (liveFrom_ == 0 && server_ != nullptr)
    {
      // Nothing but a live session: there is no script to pass or fail.
      return true;
    }
    // Short of the end for any reason -- a run_until that gave up, --frames
    // running out, the window being closed -- is a failed run: whatever the
    // rest of the script was going to check did not get checked.
    const std::size_t fileEnd = server_ != nullptr ? liveFrom_ : commands_.size();
    const bool complete = cursor_ >= fileEnd;
    std::cout << "[script] " << path_ << ": "
              << (complete ? std::string("ran to the end")
                           : "STOPPED at line " + std::to_string(commands_[cursor_].line))
              << ", " << expectFailures_ << " of " << expectations_ << " expectations failed"
              << (failures_ > expectFailures_ ? ", plus a command that failed" : "") << '\n';
    return complete && failures_ == 0;
  }

  void applyPadFlags(const orphen::port::PortRuntimeConfig &config, std::uint32_t frame,
                     orphen::port::InputSnapshot &input)
  {
    const auto listed = [frame](const std::vector<std::uint32_t> &frames) {
      return std::find(frames.begin(), frames.end(), frame) != frames.end();
    };
    constexpr std::uint16_t kRawPadTriangle = 0x0010;
    constexpr std::uint16_t kRawPadCircle = 0x0020;
    constexpr std::uint16_t kRawPadCross = 0x0040;
    constexpr std::uint16_t kRawPadSquare = 0x0080;
    // --press-confirm / --press-attack / --press-magic / --press-jump: pressed
    // and held for the one frame.
    const std::uint16_t pulse =
        static_cast<std::uint16_t>((listed(config.pressConfirmFrames) ? kRawPadCross : 0) |
                                   (listed(config.pressAttackFrames) ? kRawPadCircle : 0) |
                                   (listed(config.pressMagicFrames) ? kRawPadTriangle : 0) |
                                   (listed(config.pressJumpFrames) ? kRawPadSquare : 0));
    input.rawPressedPad = static_cast<std::uint16_t>(input.rawPressedPad | pulse);
    input.rawHeldPad = static_cast<std::uint16_t>(input.rawHeldPad | pulse);

    // --hold-attack: held only, never newly-pressed after the first frame, so
    // it arms the moon jump without also starting a sword swing on every frame
    // of the range.
    if (config.holdAttackTo != 0 && frame >= config.holdAttackFrom && frame <= config.holdAttackTo)
    {
      input.rawHeldPad = static_cast<std::uint16_t>(input.rawHeldPad | kRawPadCircle);
    }

    // --damage: land a hit on the lead on this frame.
    for (const auto &hit : config.damageFrames)
    {
      if (hit.first == frame)
      {
        input.debugDamageKind = hit.second;
      }
    }

    // --hold-triangle / --hold-circle / --hold-cross / --hold-square and the
    // D-pad and Start ones. Held for the whole inclusive range, pressed only on
    // its first frame, which is exactly what FUN_002462c8's press-then-release
    // pair reads.
    constexpr std::uint16_t kHoldBits[9] = {0x0010, 0x0020, 0x0040, 0x0080, 0x1000,
                                            0x2000, 0x4000, 0x8000, 0x0800};
    for (int index = 0; index < 9; ++index)
    {
      for (const auto &range : config.holdFaceButtons[index])
      {
        if (frame < range.first || frame > range.second)
        {
          continue;
        }
        input.rawHeldPad = static_cast<std::uint16_t>(input.rawHeldPad | kHoldBits[index]);
        if (frame == range.first)
        {
          input.rawPressedPad = static_cast<std::uint16_t>(input.rawPressedPad | kHoldBits[index]);
        }
      }
    }
  }

  bool applyStickFlags(const orphen::port::PortRuntimeConfig &config, std::uint32_t frame,
                       orphen::port::InputSnapshot &input)
  {
    const orphen::port::PortRuntimeConfig::HoldStickWindow *heldStick = nullptr;
    for (const auto &window : config.holdSticks)
    {
      if (!window.frames.has_value() ||
          (frame >= window.frames->first && frame <= window.frames->second))
      {
        heldStick = &window;
      }
    }
    if (heldStick == nullptr)
    {
      return false;
    }
    holdStick(input, heldStick->angle, heldStick->magnitude);
    return true;
  }

  void holdStick(orphen::port::InputSnapshot &input, float angle, float magnitude)
  {
    input.stickAngle = angle;
    input.stickMagnitude = magnitude;
    input.moveX = std::cos(input.stickAngle);
    input.moveY = std::sin(input.stickAngle);
    // DAT_003555FE and DAT_00355600, which FUN_0023B5D8 keeps beside the pad
    // word every frame. Without them anything that reads the stick as a
    // direction -- a dialogue menu, battle target cycling -- is unreachable.
    const std::uint16_t stickDirection =
        orphen::ported::input::FUN_0023b4e8_stick_direction_bits(input.stickMagnitude,
                                                                input.stickAngle);
    input.rawPressedStickDirection =
        static_cast<std::uint16_t>(stickDirection & ~input.rawStickDirection);
    input.rawStickDirection = stickDirection;
  }

  void releaseStick(orphen::port::InputSnapshot &input)
  {
    input.stickAngle = 0.0f;
    input.stickMagnitude = 0.0f;
    input.moveX = 0.0f;
    input.moveY = 0.0f;
    input.rawPressedStickDirection = 0;
    input.rawStickDirection = 0;
  }

} // namespace orphen::harness
