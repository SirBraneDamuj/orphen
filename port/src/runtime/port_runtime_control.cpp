#include "runtime/port_runtime.h"

#include <algorithm>
#include <iomanip>
#include <iostream>

// --script's half of the runtime: what a control script may read and poke
// between simulation steps. See harness/control_script.h. Harness code, not
// ported code -- the writes are the existing probe flags (--set-event-flag,
// --set-work, --enemy-hp, --place-slot, --arm-stream) without the frame number.

namespace orphen::port
{
  using orphen::harness::ControlField;
  using orphen::harness::ControlSubject;
  using orphen::harness::ScenarioField;
  using orphen::harness::ScenarioTarget;
  using orphen::ported::entity::SlotStatus;

  std::vector<double> PortRuntime::controlValues(const ControlSubject &subject) const
  {
    std::vector<double> values;
    switch (subject.kind)
    {
    case ControlSubject::Kind::Frame:
      values.push_back(frameCount_);
      return values;
    case ControlSubject::Kind::Mode:
      values.push_back(DAT_00354d2c_gameMode_);
      return values;
    case ControlSubject::Kind::SceneSection:
      values.push_back(DAT_003551f4_sceneSection_);
      return values;
    case ControlSubject::Kind::SceneEntry:
      values.push_back(DAT_003551f0_sceneEntry_);
      return values;
    case ControlSubject::Kind::CameraX:
      values.push_back(fieldCamera_.DAT_0058c0a8_eye().x);
      return values;
    case ControlSubject::Kind::CameraZ:
      values.push_back(fieldCamera_.DAT_0058c0a8_eye().y);
      return values;
    case ControlSubject::Kind::CameraHeight:
      values.push_back(fieldCamera_.DAT_0058c0a8_eye().z);
      return values;
    case ControlSubject::Kind::Flag:
      if (sceneScript_.loaded())
      {
        values.push_back(sceneScript_.state().FUN_00266368_eventFlag(subject.index) ? 1.0 : 0.0);
      }
      return values;
    case ControlSubject::Kind::Work:
      if (sceneScript_.loaded() &&
          subject.index < orphen::ported::script::SceneScriptState::kWorkWordCount)
      {
        values.push_back(sceneScript_.state().DAT_00355060_work[subject.index]);
      }
      return values;
    case ControlSubject::Kind::Entity:
      break;
    }

    // The five fields --scenario already reads go through its reader, so the
    // two cannot disagree about what "state" or "action" means.
    const auto scenarioField = [&]() -> std::optional<ScenarioField> {
      switch (subject.field)
      {
      case ControlField::Hp: return ScenarioField::Hp;
      case ControlField::MaxHp: return ScenarioField::MaxHp;
      case ControlField::State: return ScenarioField::State;
      case ControlField::Anim: return ScenarioField::Anim;
      case ControlField::Action: return ScenarioField::Action;
      default: return std::nullopt;
      }
    }();
    if (scenarioField.has_value())
    {
      for (const int value : scenarioValues(subject.target, *scenarioField))
      {
        values.push_back(value);
      }
      return values;
    }

    const auto read = [&](std::size_t slot) {
      const auto &entity = entityPool_.slot(slot);
      switch (subject.field)
      {
      case ControlField::Type: values.push_back(entity.typeId00); break;
      case ControlField::X: values.push_back(entity.positionX20); break;
      case ControlField::Z: values.push_back(entity.positionZ24); break;
      case ControlField::Height: values.push_back(entity.positionY28); break;
      case ControlField::Facing: values.push_back(entity.facingRadians5c); break;
      default: break;
      }
    };
    switch (subject.target.kind)
    {
    case ScenarioTarget::Kind::Lead:
      read(0);
      break;
    case ScenarioTarget::Kind::Slot:
      if (subject.target.value >= 0 &&
          static_cast<std::size_t>(subject.target.value) < entityPool_.slotCount() &&
          entityPool_.status(static_cast<std::size_t>(subject.target.value)) != SlotStatus::Free)
      {
        read(static_cast<std::size_t>(subject.target.value));
      }
      break;
    case ScenarioTarget::Kind::AnyOfType:
      for (std::size_t slot = 0; slot < entityPool_.slotCount(); ++slot)
      {
        if (entityPool_.status(slot) != SlotStatus::Free &&
            entityPool_.slot(slot).typeId00 == subject.target.value)
        {
          read(slot);
        }
      }
      break;
    }
    return values;
  }

  void PortRuntime::controlPrintEntities() const
  {
    for (std::size_t slot = 0; slot < entityPool_.slotCount(); ++slot)
    {
      if (entityPool_.status(slot) == SlotStatus::Free)
      {
        continue;
      }
      const auto &entity = entityPool_.slot(slot);
      std::cout << "[script]   slot " << std::setw(3) << slot << " type 0x" << std::hex
                << (static_cast<unsigned>(entity.typeId00) & 0xFFFFu) << std::dec << " status "
                << static_cast<int>(entityPool_.status(slot)) << " state "
                << (entity.state60 & 0xBFFF) << " anim "
                << static_cast<std::int16_t>(entity.animationA0) << " hp "
                << static_cast<std::int16_t>(entity.staggerTimer12a) << '/'
                << static_cast<std::int16_t>(entity.maxHitPoints128) << " pos " << std::fixed
                << std::setprecision(3) << entity.positionX20 << ' ' << entity.positionZ24 << ' '
                << entity.positionY28 << " facing " << entity.facingRadians5c;
      // +0x2C, only while the body is easing up a step.
      if ((entity.collisionFlags0c & 0x20000u) != 0)
      {
        std::cout << " drawn " << entity.previousY2c;
      }
      std::cout << " +04 0x" << std::hex << entity.halfword04 << " +08 0x" << entity.halfword08
                << " +0c 0x" << entity.collisionFlags0c << std::dec;
      std::cout << std::defaultfloat
                << std::setprecision(6) << '\n';
    }
  }

  void PortRuntime::controlSetEventFlag(std::uint32_t flagId)
  {
    if (!sceneScript_.loaded())
    {
      std::cout << "[script] set flag " << flagId << ": no scene script loaded\n";
      return;
    }
    sceneScript_.state().FUN_002663a0_setEventFlag(flagId);
    std::cout << "[set-event-flag] " << flagId << " raised after frame " << frameCount_
              << " -- a harness probe, not something the game does here.\n";
  }

  void PortRuntime::controlSetSpell(std::uint32_t cell, std::uint32_t item)
  {
    battleParty_.FUN_0022f620_set_loadout(cell, static_cast<std::uint8_t>(item));
    std::cout << "[set-spell] loadout[" << cell << "] = 0x" << std::hex << item << std::dec
              << " -- a harness probe, not something the game does here.\n";
  }

  void PortRuntime::controlSetWork(std::uint32_t index, std::uint32_t value)
  {
    if (!sceneScript_.loaded() || index >= orphen::ported::script::SceneScriptState::kWorkWordCount)
    {
      std::cout << "[script] set work " << index << ": out of range or no scene script loaded\n";
      return;
    }
    sceneScript_.state().DAT_00355060_work[index] = value;
    std::cout << "[set-work] work[" << index << "] = " << value << " after frame " << frameCount_
              << " -- a harness probe, not something the game does here.\n";
  }

  void PortRuntime::controlSetHp(const ScenarioTarget &target, std::uint32_t value)
  {
    const std::size_t slot =
        target.kind == ScenarioTarget::Kind::Lead ? 0 : static_cast<std::size_t>(target.value);
    if (slot >= entityPool_.slotCount())
    {
      std::cout << "[script] set hp: slot " << slot << " is out of range\n";
      return;
    }
    auto &entity = entityPool_.slot(slot);
    const std::uint16_t before = entity.staggerTimer12a;
    entity.staggerTimer12a = static_cast<std::uint16_t>(value);
    std::cout << "[enemy-hp] slot " << slot << " type 0x" << std::hex << entity.typeId00 << std::dec
              << " hp " << before << " -> " << value << " after frame " << frameCount_
              << " -- a harness probe, not something the game does here.\n";
  }

  void PortRuntime::controlStrike(std::size_t slot, std::uint32_t damage, std::uint32_t flags)
  {
    if (slot >= entityPool_.slotCount())
    {
      std::cout << "[script] strike: slot " << slot << " is out of range\n";
      return;
    }
    auto &entity = entityPool_.slot(slot);
    entity.pendingDamageBe = static_cast<std::uint16_t>(damage);
    entity.hitFlagsC2 = static_cast<std::uint16_t>(flags);
    std::cout << "[strike] slot " << slot << " type 0x" << std::hex << entity.typeId00 << std::dec
              << " damage " << static_cast<std::int16_t>(damage)
              << " -- a harness probe, not something the game does here.\n";
  }

  void PortRuntime::controlOrder(std::size_t slot, std::uint32_t action)
  {
    const std::int32_t record =
        slot < entityPool_.slotCount() ? entityPool_.slot(slot).battleActorRecord198 : -1;
    if (record < 0 || !battleEncounter_.available())
    {
      std::cout << "[script] order: slot " << slot << " has no battle record\n";
      return;
    }
    battleEncounter_.write<std::uint8_t>(
        static_cast<std::uint32_t>(record) + orphen::ported::battle::actor::kPendingAction0e,
        static_cast<std::uint8_t>(action));
    std::cout << "[order] slot " << slot << " action " << action
              << " -- a harness probe, not something the game does here.\n";
  }

  void PortRuntime::controlPlace(int slot, const orphen::ported::psm2::Vec3 &position)
  {
    controlUnplace(slot);
    PortRuntimeConfig::PlacedSlot placed;
    placed.slot = slot;
    placed.position = position;
    placed.firstFrame = 0;
    placedSlots_.push_back(placed);
  }

  void PortRuntime::controlUnplace(int slot)
  {
    std::erase_if(placedSlots_, [slot](const auto &placed) { return placed.slot == slot; });
  }

  void PortRuntime::controlArmStream(std::uint32_t offset)
  {
    // Through the flag's own pending slot, so it lands at the same point in
    // the frame --arm-stream does: just before the tick that first pays it out.
    armStreamPending_ = true;
    armStreamOffset_ = offset;
    armStreamFrame_ = 0;
  }

} // namespace orphen::port
