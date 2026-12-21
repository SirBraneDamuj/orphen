// The fly camera's entity tree and inspector window: what the harness can say
// about the pool, read once per rendered frame. Nothing here writes the pool,
// and none of it runs on the simulation step.

#include "runtime/port_runtime.h"

#include "ported/debug/original_player_param_menu.h"
#include "ported/entity/original_climb_graph.h"
#include "ported/sound/original_sound_bank.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <iomanip>
#include <iostream>
#include <sstream>

namespace orphen::port
{
  namespace
  {
    namespace entity = orphen::ported::entity;
    using orphen::harness::EntityTree;
    using orphen::harness::EntityTreeEntry;
    using orphen::harness::InspectorLine;
    using orphen::harness::InspectorLines;
    using orphen::ported::psm2::Vec3;

    constexpr float kDegreesPerRadian = 57.2957795f;

    std::string hex(std::uint32_t value, int width)
    {
      std::ostringstream stream;
      stream << std::uppercase << std::hex << std::setw(width) << std::setfill('0') << value;
      return stream.str();
    }

    std::string fixed(float value, int precision = 2)
    {
      std::ostringstream stream;
      stream << std::fixed << std::setprecision(precision) << value;
      return stream.str();
    }

    std::string vec(float x, float y, float z)
    {
      return "(" + fixed(x) + ", " + fixed(y) + ", " + fixed(z) + ")";
    }

    std::string slotName(std::int32_t slot) { return slot < 0 ? "none" : std::to_string(slot); }

    const char *handlerSourceName(entity::ActorHandlerSource source)
    {
      using Source = entity::ActorHandlerSource;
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

    const char *slotStatusName(entity::SlotStatus status)
    {
      switch (status)
      {
      case entity::SlotStatus::ScriptSpawned: return "script spawned";
      case entity::SlotStatus::Allocated: return "allocated";
      case entity::SlotStatus::Free:
      default: return "free";
      }
    }

    // "FUN_002cd0a0 (enemy)" -> "enemy". The tree has room for the noun, not
    // the address.
    std::string shortHandlerName(const char *name)
    {
      if (name == nullptr)
      {
        return {};
      }
      const std::string full(name);
      const auto open = full.find('(');
      const auto close = full.rfind(')');
      if (open == std::string::npos || close == std::string::npos || close <= open)
      {
        return full;
      }
      return full.substr(open + 1, close - open - 1);
    }

    void heading(InspectorLines &lines, std::string text)
    {
      if (!lines.empty())
      {
        lines.push_back({});
      }
      lines.push_back({std::move(text), true});
    }

    void line(InspectorLines &lines, std::string text) { lines.push_back({std::move(text), false}); }
  } // namespace

  void PortRuntime::updateFlyCamera(float deltaSeconds, const InputSnapshot &input)
  {
    // Rebuilt every frame the tree can be seen, so it is never a frame behind
    // what the click is aimed at.
    if (mapViewer_.flyCameraActive() || input.toggleFlyCameraRequested)
    {
      mapViewer_.setEntityTree(buildEntityTree());
      mapViewer_.setPlayerParams(leadPlayerParams());
      if (mapViewer_.inventoryVisible())
      {
        mapViewer_.setInventory(inventoryView());
      }
      if (mapViewer_.voiceCheckVisible())
      {
        mapViewer_.setVoiceCheck(voiceCheckView(mapViewer_.voiceCheckVoiceId()));
      }
      if (mapViewer_.mapSelectVisible())
      {
        mapViewer_.setMapSelect(mapSelectView(mapViewer_.mapSelectSection()));
      }
    }
    mapViewer_.updateFlyCamera(deltaSeconds, input);
    // Between steps, never inside one: a --frames run cannot click a menu.
    // Then the panels again, so an edit -- or a panel opened this frame --
    // shows on the frame it was made.
    applyHarnessRequests(mapViewer_.takeHarnessRequests());
    if (mapViewer_.flyCameraActive())
    {
      mapViewer_.setPlayerParams(leadPlayerParams());
      if (mapViewer_.inventoryVisible())
      {
        mapViewer_.setInventory(inventoryView());
      }
      if (mapViewer_.voiceCheckVisible())
      {
        mapViewer_.setVoiceCheck(voiceCheckView(mapViewer_.voiceCheckVoiceId()));
      }
      if (mapViewer_.mapSelectVisible())
      {
        mapViewer_.setMapSelect(mapSelectView(mapViewer_.mapSelectSection()));
      }
    }
    if (const auto slot = mapViewer_.inspectedEntitySlot(); slot.has_value())
    {
      mapViewer_.setEntityInspectorLines(describeEntity(*slot));
    }
    else if (const auto primitive = mapViewer_.inspectedMapPrimitive(); primitive.has_value())
    {
      mapViewer_.setEntityInspectorLines(describeMapPrimitive(*primitive));
    }
  }

  orphen::harness::PlayerParamsView PortRuntime::leadPlayerParams() const
  {
    orphen::harness::PlayerParamsView view;
    // Slot 0 is built from its own descriptor rather than allocated, so it
    // counts as present whenever the viewer has a lead to draw.
    view.available = entityPool_.status(0) != entity::SlotStatus::Free || mapViewer_.hasLeadPlayerView();
    const auto &lead = entityPool_.leadPlayer();
    view.hitPoints = static_cast<std::int16_t>(lead.staggerTimer12a);
    view.maxHitPoints = static_cast<std::int16_t>(lead.maxHitPoints128);
    view.strength = static_cast<std::int16_t>(lead.attackPower12c);
    view.defence = static_cast<std::int16_t>(lead.defence12e);
    return view;
  }

  bool PortRuntime::applyHarnessRequests(const std::vector<orphen::harness::HarnessRequest> &requests)
  {
    using Request = orphen::harness::HarnessRequest;
    for (const auto &request : requests)
    {
      switch (request.kind)
      {
      case Request::Kind::StepPlayerParam:
      {
        auto &lead = entityPool_.leadPlayer();
        orphen::ported::debug::FUN_0026bc50_step_player_param(lead, request.param, request.step);
        std::cout << "[debug] player params hp " << static_cast<std::int16_t>(lead.staggerTimer12a) << '/'
                  << static_cast<std::int16_t>(lead.maxHitPoints128) << " str "
                  << static_cast<std::int16_t>(lead.attackPower12c) << " def "
                  << static_cast<std::int16_t>(lead.defence12e) << '\n';
        break;
      }
      case Request::Kind::Heal:
      case Request::Kind::Hit:
      {
        // The 0..5 keys' own path, so a menu item and its key do the same.
        InputSnapshot keys;
        keys.debugHealRequested = request.kind == Request::Kind::Heal;
        keys.debugDamageKind = request.kind == Request::Kind::Hit ? request.hitKind : 0;
        applyDebugDamageKeys(keys);
        break;
      }
      case Request::Kind::AdjustItemCount:
        adjustItemCountFromHarness(request.item, request.delta);
        break;
      case Request::Kind::CycleLoadout:
        cycleLoadoutFromHarness(request.slot, request.delta);
        break;
      case Request::Kind::SelectCharacter:
        harnessLoadoutRow_ = request.loadoutRow;
        break;
      case Request::Kind::PlayVoice:
        playVoiceFromHarness(request.voiceId, request.clip);
        break;
      case Request::Kind::StopVoice:
        soundEngine_.FUN_00206a48_stop_voice_line();
        voiceCheckPlayingClip_ = -1;
        break;
      case Request::Kind::SelectMap:
        FUN_00268e20_select_map(request.mapSection, request.mapPosition);
        break;
      case Request::Kind::ToggleGallery:
        setGalleryOpen(!galleryOpen());
        break;
      case Request::Kind::GallerySelect:
      case Request::Kind::GalleryAnimation:
      case Request::Kind::GalleryPlay:
      case Request::Kind::GalleryStep:
      case Request::Kind::GalleryRestart:
        if (!galleryOpen())
        {
          break;
        }
        if (request.kind == Request::Kind::GallerySelect)
        {
          if (request.delta != 0)
          {
            gallery_->selectRelative(request.delta);
          }
          else
          {
            gallery_->select(request.slot);
          }
        }
        else if (request.kind == Request::Kind::GalleryAnimation)
        {
          gallery_->cycleAnimation(request.delta);
        }
        else if (request.kind == Request::Kind::GalleryPlay)
        {
          gallery_->togglePlaying();
        }
        else if (request.kind == Request::Kind::GalleryStep)
        {
          gallery_->stepOnce();
        }
        else
        {
          gallery_->restartAnimation();
        }
        publishGallery();
        break;
      }
    }
    return !requests.empty();
  }

  // ------------------------------------------------------- the object gallery

  void PortRuntime::setGalleryOpen(bool open)
  {
    if (!open)
    {
      if (mapViewer_.galleryActive())
      {
        std::cout << "[gallery] back to the scene at frame " << frameCount_ << '\n';
      }
      mapViewer_.setGalleryActive(false);
      gallery_.reset();
      return;
    }
    if (galleryOpen())
    {
      return;
    }

    // Everything FUN_00229c40 has initialised since the scene loaded, so a type
    // that has been and gone is still on the shelf, plus whatever is in the pool
    // under a type it was stamped with later (0x37 followers, 0x38 roles) and
    // the lead, which is built outside the allocator.
    std::vector<std::int32_t> types = entityPool_.typesInitializedSinceReset();
    const auto add = [&types](std::int32_t typeId) {
      if (typeId > 0 && std::find(types.begin(), types.end(), typeId) == types.end())
      {
        types.push_back(typeId);
      }
    };
    add(entityPool_.leadPlayer().effectiveTypeId());
    entityPool_.forEachActive([&](std::size_t, const entity::OriginalEntity &actor) { add(actor.effectiveTypeId()); });
    // 0x38 and 0x37 are roles stamped over a real type, not types of their
    // own; their effectiveTypeId above is the one with the model.
    types.erase(std::remove_if(types.begin(), types.end(),
                               [](std::int32_t typeId) { return typeId == 0x37 || typeId == 0x38; }),
                types.end());
    std::sort(types.begin(), types.end());

    ObjectGallery::Sources sources;
    sources.sceneResources = mapViewer_.loadedSceneResources();
    sources.discRoot = discRoot_;
    sources.descriptors = &descriptorTable_;
    sources.mapProps = &mapPropTable_;
    sources.stageBank = DAT_00355208_mapPropBank_;
    sources.sceneTextures = &modelStore_.textureSlots();
    sources.nameForType = [this](std::int32_t typeId) {
      const auto handler = actorDispatchTable_.FUN_00239ce0_resolve(static_cast<std::int16_t>(typeId));
      std::string name = shortHandlerName(entity::actorHandlerName(handler.address));
      return name.empty() ? std::string(handlerSourceName(handler.source)) : name;
    };
    const auto loaded = mapViewer_.loadedDiscScene();
    sources.sceneName = loaded.has_value() ? orphen::harness::sceneName(*loaded) : std::string("<no scene>");

    gallery_ = std::make_unique<ObjectGallery>();
    gallery_->build(sources, types);
    std::cout << "[gallery] scene paused at frame " << frameCount_ << '\n';
    mapViewer_.setGalleryActive(true);
    publishGallery();
  }

  bool PortRuntime::selectGalleryType(std::int32_t typeId)
  {
    if (!galleryOpen() || !gallery_->selectType(typeId))
    {
      return false;
    }
    publishGallery();
    return true;
  }

  void PortRuntime::publishGallery()
  {
    if (gallery_ == nullptr)
    {
      return;
    }
    mapViewer_.setGalleryFrame(gallery_->view(), gallery_->objectViews(), &gallery_->textureSlots());
  }

  orphen::harness::VoiceCheckView PortRuntime::voiceCheckView(int voiceId)
  {
    namespace sound = orphen::ported::sound;
    auto &view = voiceCheckCache_;
    const int entryCount = static_cast<int>(voiceIndex_.FUN_00221c40_entryCount());
    if (view.voiceId != voiceId || view.entryCount != entryCount)
    {
      view = {};
      view.available = voiceIndex_.valid();
      view.entryCount = entryCount;
      view.voiceId = voiceId;
      const auto id = static_cast<std::uint32_t>(voiceId);
      const std::uint32_t packClips = voiceIndex_.bankClipCount(id);
      view.pack = packClips != 0;
      for (std::uint32_t clip = 0; clip < std::max<std::uint32_t>(packClips, 1); ++clip)
      {
        const auto bank = voiceIndex_.FUN_00206f08_bankClip(id, clip);
        if (!bank.valid)
        {
          continue;
        }
        const double samples = static_cast<double>(bank.sizeBytes / sound::kAdpcmBlockBytes) *
                               static_cast<double>(sound::kAdpcmBlockSamples);
        view.clips.push_back({static_cast<int>(clip), static_cast<float>(samples / sound::kVoiceSampleRate)});
      }
      if (!voiceIndex_.hasAudio())
      {
        view.reason = "NO VOICE.BIN: LENGTHS ONLY";
      }
      else if (!voiceAudioEnabled_)
      {
        view.reason = "AUDIO IS OFF (--NO-AUDIO)";
      }
      view.canPlay = view.reason.empty();
    }
    // The mixer's word for it, not DAT_00356788: the panel plays around the
    // simulation, so the hold that paces a cutscene never starts.
    view.playing = soundEngine_.voiceLinePlaying();
    if (!view.playing)
    {
      voiceCheckPlayingClip_ = -1;
    }
    view.playingClip = view.playing && voiceCheckPlayingId_ == voiceId ? voiceCheckPlayingClip_ : -1;
    return view;
  }

  // FUN_002696a0's Circle, less the simulation. The original goes through
  // channel 2 of DAT_00356480 and leaves DAT_00356788 counting down, which in
  // the port would let a harness click hold a cutscene's 0x1A or a spell's
  // voice wait. This decodes the same clip FUN_00206f08 would and hands it to
  // the voice line directly, so a --frames run is the same with or without it.
  void PortRuntime::playVoiceFromHarness(int voiceId, int clip)
  {
    if (!voiceAudioEnabled_ || !voiceIndex_.hasAudio() || voiceId <= 0 || clip < 0)
    {
      return;
    }
    const std::vector<std::uint8_t> adpcm =
        voiceIndex_.readBankClipAdpcm(static_cast<std::uint32_t>(voiceId), static_cast<std::uint32_t>(clip));
    if (adpcm.empty())
    {
      return;
    }
    soundEngine_.FUN_00207010_play_voice_line(orphen::ported::sound::decodePsAdpcm(adpcm).samples,
                                              static_cast<float>(orphen::ported::sound::kVoiceSampleRate));
    voiceCheckPlayingId_ = voiceId;
    voiceCheckPlayingClip_ = clip;
    std::cout << "[voice check] voice " << voiceId << " sub " << clip << '\n';
  }

  orphen::harness::MapSelectView PortRuntime::mapSelectView(int section) const
  {
    orphen::harness::MapSelectView view;
    view.section = section;
    view.pendingRequest = DAT_003551ec_sceneRequest_;
    const auto loaded = mapViewer_.loadedDiscScene();
    view.currentScene = loaded.has_value() ? orphen::harness::sceneName(*loaded) : std::string("<none>");
    const std::vector<std::int16_t> ids = itemDatabase_.FUN_0022a300_sceneIds(section);
    view.available = itemDatabase_.loaded();
    const auto &onDisc = mapViewer_.discScenes();
    for (std::size_t position = 0; position < ids.size(); ++position)
    {
      orphen::harness::MapSelectEntryView entry;
      entry.position = static_cast<int>(position);
      entry.id = ids[position];
      // FUN_00268E20:30-35: "MP%02d%02d" of section and id below 0xE,
      // "BG%02d" of the id in section 14.
      char label[16];
      if (section < kGroupEScene)
      {
        std::snprintf(label, sizeof(label), "MP%02d%02d", section, entry.id);
      }
      else
      {
        std::snprintf(label, sizeof(label), "BG%02d", entry.id);
      }
      entry.label = label;
      // A section-14 pick goes through DAT_003551F8, which FUN_0022A418 loads
      // by position; anything else loads (section, id).
      const orphen::harness::McbSceneSelection scene{
          static_cast<std::uint16_t>(section),
          static_cast<std::uint16_t>(section < kGroupEScene ? entry.id : static_cast<int>(position))};
      entry.scene = orphen::harness::sceneName(scene);
      const bool slotted = std::any_of(onDisc.begin(), onDisc.end(), [&](const orphen::harness::McbSceneSelection &at) {
        return at.section == scene.section && at.entry == scene.entry;
      });
      // FUN_00268E20:91 ignores MP0099 and :113 the first line of section
      // 14, which is id 99 as well. MP1211 is held back: it is the title with
      // DAT_003555C7 raised, and the port reads that byte as a constant 0.
      const bool ignored = section < kGroupEScene ? section == 0 && entry.id == 99 : position == 0;
      const bool unmodelled = section == 0xC && entry.id == 11;
      entry.selectable = slotted && !ignored && !unmodelled;
      entry.why = ignored ? "GAME IGNORES IT" : unmodelled ? "NEEDS DAT_003555C7" : !slotted ? "NO MCB0 SLOT" : "";
      entry.current = loaded.has_value() && loaded->section == scene.section && loaded->entry == scene.entry;
      view.entries.push_back(std::move(entry));
    }
    return view;
  }

  // FUN_00268E20:79-128, the branch a pick takes. Nothing loads here: the
  // request words are written and FUN_002239C8 spends them at the top of the
  // next field frame, exactly as for a door. The two writes it makes to close
  // the debug menu (uGpffffb0e4, uGpffffb124) have nothing to close.
  void PortRuntime::FUN_00268e20_select_map(int section, int position)
  {
    const std::vector<std::int16_t> ids = itemDatabase_.FUN_0022a300_sceneIds(section);
    if (position < 0 || position >= static_cast<int>(ids.size()))
    {
      return;
    }
    // :80-81. uGpffffae10/ae14, the pair opcode 0x3A reads, take the scene the
    // game thinks it is in before anything else is touched.
    DAT_00354d80_backupSection_ = DAT_003551f4_sceneSection_;
    DAT_00354d84_backupEntry_ = DAT_003551f0_sceneEntry_;
    std::uint32_t request = 0;
    if (section < kGroupEScene)
    {
      const int id = ids[static_cast<std::size_t>(position)];
      // :89-90 write the scene words before :91 can bail on MP0099.
      DAT_003551f4_sceneSection_ = section;
      DAT_003551f0_sceneEntry_ = id;
      if (section == 0 && id == 99)
      {
        return;
      }
      // :92-106. s12_e010 is the title: picking it asks for the opening movie
      // FUN_0022A418 would otherwise only queue on a cold load.
      constexpr int kTitleSection = 0xC;
      constexpr int kTitleEntry = 10;
      // :99-102, id 11, is the title again with DAT_003555C7 raised and
      // DAT_003555DA dropped. The port has no DAT_003555C7, so the panel does
      // not offer it (mapSelectView).
      if (section == kTitleSection && id == kTitleEntry)
      {
        DAT_003555d2_movieRequest_ = 0x12;
      }
    }
    else
    {
      // :113-119. Line 1 of section 14 is ignored; the rest go by position,
      // with the lead's position kept for the way back, as FUN_002610A8
      // keeps it.
      if (position == 0)
      {
        return;
      }
      request = 0x20000u;
      DAT_003551f8_groupEntry_ = position;
      const auto &lead = entityPool_.leadPlayer();
      DAT_0031e668_departurePosition_ = {lead.positionX20, lead.positionZ24, lead.positionY28};
    }
    // :120-127. Bit 0x2000 puts the lead on the scene's own spawn.
    DAT_003551ec_sceneRequest_ = request | 0x2001u;
    std::cout << "[map select] MP" << (section < 10 ? "0" : "") << section << " line " << position + 1
              << ": request 0x" << std::hex << DAT_003551ec_sceneRequest_ << std::dec << " (frame "
              << frameCount_ << ")\n";
  }

  bool PortRuntime::selectEntity(std::size_t slot)
  {
    if (!mapViewer_.selectEntity(slot))
    {
      return false;
    }
    mapViewer_.setEntityInspectorLines(describeEntity(slot));
    return true;
  }

  std::string PortRuntime::entityInspectorTitle() const
  {
    const auto slot = mapViewer_.inspectedEntitySlot();
    if (!slot.has_value())
    {
      if (const auto primitive = mapViewer_.inspectedMapPrimitive(); primitive.has_value())
      {
        return "Map primitive " + std::to_string(*primitive);
      }
      return {};
    }
    const auto &actor = entityPool_.slot(*slot);
    return "Entity " + std::to_string(*slot) + " - type 0x" +
           hex(static_cast<std::uint16_t>(actor.typeId00), 4);
  }

  orphen::harness::EntityTree PortRuntime::buildEntityTree() const
  {
    constexpr std::size_t kSlots = entity::kEntitySlotCount;
    std::array<bool, kSlots> occupied{};
    // Slot 0 is the lead and is built from its own descriptor rather than
    // allocated like the rest; FUN_00239ce0's walk starts above it.
    occupied[0] = entityPool_.status(0) != entity::SlotStatus::Free || mapViewer_.hasLeadPlayerView();
    for (std::size_t slot = 1; slot < kSlots; ++slot)
    {
      occupied[slot] = entityPool_.status(slot) != entity::SlotStatus::Free;
    }

    std::array<const SceneObjectView *, kSlots> views{};
    for (const auto &view : mapViewer_.sceneObjectViews())
    {
      if (view.slot < kSlots)
      {
        views[view.slot] = &view;
      }
    }

    // +0x192, kept only where it names an occupied slot other than itself.
    const auto parentOf = [&](std::size_t slot) -> std::optional<std::size_t> {
      const std::int16_t parent = entityPool_.slot(slot).parentSlot192;
      if (parent < 0 || static_cast<std::size_t>(parent) >= kSlots || static_cast<std::size_t>(parent) == slot ||
          !occupied[static_cast<std::size_t>(parent)])
      {
        return std::nullopt;
      }
      return static_cast<std::size_t>(parent);
    };

    std::array<std::vector<std::size_t>, kSlots> children;
    std::vector<std::size_t> roots;
    for (std::size_t slot = 0; slot < kSlots; ++slot)
    {
      if (!occupied[slot])
      {
        continue;
      }
      if (const auto parent = parentOf(slot); parent.has_value())
      {
        children[*parent].push_back(slot);
      }
      else
      {
        roots.push_back(slot);
      }
    }

    EntityTree tree;
    std::array<bool, kSlots> visited{};
    const auto label = [&](std::size_t slot) {
      const auto &actor = entityPool_.slot(slot);
      std::string text = hex(static_cast<std::uint16_t>(actor.typeId00), 4) + " ";
      if (slot == 0)
      {
        text += "lead";
      }
      else if (slot == entity::kCameraSlot && static_cast<std::uint16_t>(actor.typeId00) == entity::kCameraSlotType)
      {
        text += "camera";
      }
      else
      {
        const auto handler = actorDispatchTable_.FUN_00239ce0_resolve(actor.typeId00);
        std::string name = shortHandlerName(entity::actorHandlerName(handler.address));
        text += name.empty() ? handlerSourceName(handler.source) : name;
        // Opcode 0x66 stamps type 0x38 over the real one and parks it at
        // +0x1CE; without it every role reads the same.
        if (actor.typeId00 == 0x38)
        {
          text += " of " + hex(static_cast<std::uint16_t>(actor.originalType1ce), 4);
        }
      }
      if ((actor.descriptorFlags02 & 0x0200u) != 0)
      {
        text += " nodraw";
      }
      return text;
    };
    // An attached entity's own +0x20..+0x28 are bone-local. Its view has the
    // world point when it is drawn; when it is not, its parent's is the best
    // there is.
    const auto origin = [&](std::size_t slot, const Vec3 &parentOrigin, bool hasParent) {
      if (views[slot] != nullptr)
      {
        return views[slot]->worldOrigin;
      }
      const auto &actor = entityPool_.slot(slot);
      if (hasParent)
      {
        return parentOrigin;
      }
      return Vec3{actor.positionX20, actor.positionZ24, actor.positionY28};
    };

    // Depth first, in slot order at every level. The visited set guards a
    // +0x192 cycle, which the original would walk forever.
    struct Pending
    {
      std::size_t slot;
      int depth;
      Vec3 parentOrigin;
      bool hasParent;
    };
    std::vector<Pending> stack;
    for (auto root = roots.rbegin(); root != roots.rend(); ++root)
    {
      stack.push_back({*root, 0, {}, false});
    }
    const auto drain = [&]() {
      while (!stack.empty())
      {
        const Pending pending = stack.back();
        stack.pop_back();
        if (visited[pending.slot])
        {
          continue;
        }
        visited[pending.slot] = true;
        const auto &actor = entityPool_.slot(pending.slot);
        EntityTreeEntry entry;
        entry.slot = pending.slot;
        entry.depth = pending.depth;
        entry.label = label(pending.slot);
        entry.origin = origin(pending.slot, pending.parentOrigin, pending.hasParent);
        entry.radius = actor.radius54;
        entry.height = actor.height58;
        tree.push_back(entry);
        const auto &kids = children[pending.slot];
        for (auto child = kids.rbegin(); child != kids.rend(); ++child)
        {
          stack.push_back({*child, pending.depth + 1, entry.origin, true});
        }
      }
    };
    drain();
    // Whatever only a cycle reaches: list it at the top level rather than lose it.
    for (std::size_t slot = 0; slot < kSlots; ++slot)
    {
      if (occupied[slot] && !visited[slot])
      {
        stack.push_back({slot, 0, {}, false});
        drain();
      }
    }
    return tree;
  }

  orphen::harness::InspectorLines PortRuntime::describeEntity(std::size_t slot) const
  {
    InspectorLines lines;
    if (slot >= entity::kEntitySlotCount)
    {
      return lines;
    }
    const auto &actor = entityPool_.slot(slot);
    const SceneObjectView *view = nullptr;
    for (const auto &candidate : mapViewer_.sceneObjectViews())
    {
      if (candidate.slot == slot)
      {
        view = &candidate;
      }
    }

    heading(lines, "SLOT " + std::to_string(slot) + "  TYPE 0x" +
                       hex(static_cast<std::uint16_t>(actor.typeId00), 4));
    // FUN_0022a418 rebuilds slot 0 from its own descriptor rather than through
    // the allocator, so its status byte says nothing about it.
    line(lines, slot == 0 ? std::string("status    the lead, built outside the allocator")
                          : std::string("status    ") + slotStatusName(entityPool_.status(slot)));
    if (actor.typeId00 == 0x38)
    {
      line(lines, "role of   0x" + hex(static_cast<std::uint16_t>(actor.originalType1ce), 4) +
                      " (+1CE), body 0x" + hex(static_cast<std::uint16_t>(actor.recordId130), 4));
    }
    if (slot == entity::kCameraSlot && static_cast<std::uint16_t>(actor.typeId00) == entity::kCameraSlotType)
    {
      line(lines, "the camera slot; its position is the sound listener");
    }
    {
      const auto handler = actorDispatchTable_.FUN_00239ce0_resolve(actor.typeId00);
      // What FUN_00239ce0's tables say for the type, whether or not the walk
      // reaches this slot.
      std::string text = std::string("handler   ") + handlerSourceName(handler.source);
      if (handler.address != 0)
      {
        text += " 0x" + hex(handler.address, 8);
        line(lines, text);
        const char *name = entity::actorHandlerName(handler.address);
        line(lines, std::string("          ") + (name != nullptr ? name : "unnamed") +
                        (entity::actorHandlerIsImplemented(handler.address) ? "" : "  UNIMPLEMENTED"));
      }
      else
      {
        line(lines, text + " (unresolved)");
      }
    }

    heading(lines, "ATTACHMENT  +192");
    if (actor.parentSlot192 >= 0)
    {
      line(lines, "parent    " + std::to_string(actor.parentSlot192) + "  bone " +
                      std::to_string(actor.attachBone194) +
                      (actor.attachBone194 < 0 ? " (position only)" : " (whole matrix)"));
    }
    else
    {
      line(lines, "parent    none");
    }
    {
      std::string kids;
      for (std::size_t other = 0; other < entity::kEntitySlotCount; ++other)
      {
        if (other != slot && entityPool_.status(other) != entity::SlotStatus::Free &&
            entityPool_.slot(other).parentSlot192 == static_cast<std::int16_t>(slot))
        {
          kids += (kids.empty() ? "" : ", ") + std::to_string(other);
        }
      }
      line(lines, "children  " + (kids.empty() ? std::string("none") : kids));
    }

    heading(lines, "TRANSFORM");
    line(lines, "pos +20   " + vec(actor.positionX20, actor.positionZ24, actor.positionY28));
    if (view != nullptr)
    {
      line(lines, "world     " + vec(view->worldOrigin.x, view->worldOrigin.y, view->worldOrigin.z));
    }
    line(lines, "facing    " + fixed(actor.facingRadians5c * kDegreesPerRadian, 1) + " deg  (+5C " +
                    fixed(actor.facingRadians5c, 3) + ")");
    line(lines, "velocity  " + vec(actor.velocityX3c, actor.velocityZ40, actor.verticalVelocity44));
    line(lines, "floor +4C " + fixed(actor.groundHeight4c) + "  prev " + fixed(actor.previousGroundHeight50));
    line(lines, "contact   0x" + hex(actor.collisionFlags0c, 8) +
                    ((actor.collisionFlags0c & 1u) != 0 ? " grounded" : " airborne"));
    line(lines, "size      radius " + fixed(actor.radius54) + "  height " + fixed(actor.height58));
    line(lines, "hit vol   radius " + fixed(actor.hitVolumeRadius11c) + "  height " +
                    fixed(actor.hitVolumeHeight120));
    if (actor.scale14c != 1.0f || actor.scaleZ150 != 1.0f || actor.rotationX154 != 0.0f ||
        actor.rotationY158 != 0.0f)
    {
      line(lines, "scale     " + fixed(actor.scale14c) + " / " + fixed(actor.scaleZ150) + "  tilt " +
                      fixed(actor.rotationX154, 3) + ", " + fixed(actor.rotationY158, 3));
    }

    heading(lines, "STATE");
    line(lines, "state +60 " + std::to_string(actor.state60) + "  timer +A4 " +
                    std::to_string(actor.stateResetA4));
    line(lines, "anim +A0  " + std::to_string(actor.animationA0) + "  cursor +A8 " +
                    std::to_string(actor.timelineCursorA8));
    line(lines, "pose +AC  " + std::to_string(actor.poseColumnAc) + "  from " +
                    std::to_string(actor.previousPoseColumnAe) + "  blend " + fixed(actor.animationBlend13c));
    if (actor.freezeTimerBd != 0)
    {
      line(lines, "frozen    " + std::to_string(actor.freezeTimerBd) + " frames (+BD)");
    }

    heading(lines, "FLAGS");
    line(lines, "+02 " + hex(actor.descriptorFlags02, 4) + "  +04 " + hex(actor.halfword04, 4) + "  +06 " +
                    hex(actor.flags06, 4) + "  +08 " + hex(actor.halfword08, 4));
    line(lines, "+6C " + hex(actor.flagWord6c, 8) + "  +70 " + hex(actor.flagWord70, 8));
    line(lines, "+96 " + hex(actor.battleFlags96, 2) + "  +AA " + hex(actor.flagsAa, 4));
    {
      std::string notes;
      if ((actor.descriptorFlags02 & 0x0200u) != 0)
      {
        notes += " nodraw";
      }
      if ((actor.halfword08 & 0x40u) != 0)
      {
        notes += " overlay-bucket";
      }
      if ((actor.halfword04 & 0x100u) != 0)
      {
        notes += " no-physics";
      }
      if ((actor.halfword04 & 0x800u) != 0)
      {
        notes += " fading";
      }
      if (!notes.empty())
      {
        line(lines, "         " + notes);
      }
    }

    if (actor.maxHitPoints128 != 0 || actor.attackPower12c != 0 || actor.defence12e != 0)
    {
      heading(lines, "COMBAT");
      line(lines, "hp        " + std::to_string(actor.staggerTimer12a) + " / " +
                      std::to_string(actor.maxHitPoints128) + "  pending " + std::to_string(actor.pendingDamageBe));
      line(lines, "attack    " + std::to_string(actor.attackPower12c) + "  defence " +
                      std::to_string(actor.defence12e));
      line(lines, "last hit  by " + slotName(actor.lastAttackerSlotCc) + "  reaction " +
                      std::to_string(actor.hitReactionBc));
    }

    heading(lines, "LINKS");
    line(lines, "interact  " + slotName(actor.interactTarget68) + " (+68)  blocked by " +
                    slotName(actor.blockedBy64) + " (+64)");
    line(lines, "placement " + slotName(actor.placementRecordIndex98) + " (+98)  record id " +
                    std::to_string(actor.recordId130) + " (+130)");
    if (actor.lightSlot195 >= 0)
    {
      line(lines, "light     " + std::to_string(actor.lightSlot195) + " (+195)");
    }

    heading(lines, "MODEL");
    if (const auto descriptor = descriptorTable_.FUN_00229980_resolve(static_cast<std::uint16_t>(actor.typeId00));
        descriptor.has_value())
    {
      std::string text = "descriptor 0x" + hex(descriptor->recordAddress, 8) + "  model " +
                         std::to_string(descriptor->modelIndex0x00);
      line(lines, text);
      if (descriptor->modelRecordAddress != 0)
      {
        if (const auto record = descriptorTable_.readModelRecord(descriptor->modelRecordAddress);
            record.has_value())
        {
          line(lines, "mesh      grp_" + hex(record->meshId0x00, 4) + "  tex_" + hex(record->texId0x02, 4));
        }
      }
    }
    else
    {
      line(lines, "descriptor unresolved");
    }
    if (view != nullptr)
    {
      line(lines, std::string("drawn     ") + (view->model != nullptr ? "model" : "box only") + "  bones " +
                      std::to_string(view->bonePalette.size()) + "  texture slot " +
                      std::to_string(view->textureSlot));
      line(lines, "fade +134 " + std::to_string(view->fadeLevel) + "  tint +138 " + hex(view->fadeColor138, 6) +
                      "  bias +133 " + std::to_string(view->depthBias133));
    }
    else
    {
      line(lines, "drawn     no");
    }
    return lines;
  }

  // A map primitive picked in the fly view: the 0x78 collision record and the
  // 0x80 draw record, which share an index, and who is standing on it.
  orphen::harness::InspectorLines PortRuntime::describeMapPrimitive(std::size_t primitiveIndex) const
  {
    InspectorLines lines;
    const auto *map = mapViewer_.loadedMap();
    if (map == nullptr || primitiveIndex >= map->DAT_003556ac_dRecords80.size() ||
        primitiveIndex >= map->DAT_003556b0_dRecords78.size())
    {
      line(lines, "no such primitive");
      return lines;
    }
    const auto &record80 = map->DAT_003556ac_dRecords80[primitiveIndex];
    const auto &record78 = map->DAT_003556b0_dRecords78[primitiveIndex];
    const auto &indices = record78.vertexIndices;
    const bool triangle = indices[2] == indices[3];

    heading(lines, "MAP PRIMITIVE " + std::to_string(primitiveIndex));
    line(lines, std::string("shape     ") + (triangle ? "triangle" : "quad") + "  drawn as " +
                    std::to_string(record80.triangleCount) + " tri");
    line(lines, "centre    " + vec(record80.center.x, record80.center.y, record80.center.z) + "  r " +
                    fixed(record80.radius));
    const Vec3 &normal = record78.unitNormal[0];
    line(lines, "normal    " + vec(normal.x, normal.y, normal.z) + "  slope " +
                    fixed(record78.slopeAngle[0] * kDegreesPerRadian, 1) + " deg");
    if (record78.bounds.valid)
    {
      line(lines, "bounds    " + vec(record78.bounds.min.x, record78.bounds.min.y, record78.bounds.min.z));
      line(lines, "       to " + vec(record78.bounds.max.x, record78.bounds.max.y, record78.bounds.max.z));
    }
    if (const auto item = mapViewer_.flyViewDrawItem(primitiveIndex); item.has_value())
    {
      line(lines, "fly view  drawn  fade " +
                      (item->fade == 0 ? std::string("opaque") : "0x" + hex(item->fade, 2)) +
                      (item->nearClipped ? "  near clipped" : ""));
    }
    else
    {
      line(lines, "fly view  not in the draw list");
    }

    // record78 +0x00. The bits named here are the ones psm2_ground_query.cpp
    // tests; anything else shows only in the hex.
    heading(lines, "COLLISION (0x78 RECORD)");
    {
      const std::uint32_t word = record78.leadingWord;
      std::string notes = (word & 0x800u) != 0 ? "ground" : "not ground";
      if ((word & 0x100u) != 0)
      {
        notes += " ceiling";
      }
      if ((word & 0x200u) != 0)
      {
        notes += " flat-height";
      }
      if ((word & 0x10000u) != 0)
      {
        notes += " dynamic";
      }
      line(lines, "+00       0x" + hex(word, 8) + "  " + notes);
    }
    {
      const std::uint32_t terrain = record78.terrainFlags;
      std::string notes;
      if (entity::isClimbLipTerrain(terrain))
      {
        notes += "  climb-lip";
      }
      else if (entity::isClimbableTerrain(terrain))
      {
        notes += "  climbable";
      }
      if ((terrain & 0x01000000u) != 0)
      {
        notes += "  hazard";
      }
      line(lines, "terrain   0x" + hex(terrain, 8) + " (+04)" + notes);
    }
    line(lines, "selector  0x" + hex(record78.selector, 4) + "  +12 0x" + hex(record78.byte12, 2) + "  +13 0x" +
                    hex(record78.byte13, 2));

    heading(lines, "DRAW (0x80 RECORD)");
    line(lines, "flags     0x" + hex(record80.primitiveFlags, 8) + " (+70)" +
                    ((record80.primitiveFlags & 0x20u) != 0 ? "  hidden" : ""));
    line(lines, "alpha     0x" + hex(record80.staticAlpha, 2) + " (+2D)  fade 0x" + hex(record80.dynamicFade, 2) +
                    " (+2E)");
    line(lines, "blend     0x" + hex(record80.blendParam, 2) + " (+2C)  colour " +
                    std::to_string(record80.colourIndex) + "  normal " + std::to_string(record80.normalIndex));
    for (std::size_t slot = 0; slot < record80.materialSlots.size(); ++slot)
    {
      const auto &material = record80.materialSlots[slot];
      if (!material.present())
      {
        continue;
      }
      line(lines, "slot " + std::to_string(slot) + "    type 0x" + hex(material.type, 2) + "  a 0x" +
                      hex(material.alpha, 2) + "  f 0x" + hex(material.flags, 2));
      if (material.textured())
      {
        std::string text = "          uv";
        for (std::size_t corner = 0; corner < 4; ++corner)
        {
          text += " " + std::to_string(material.textureCoordinates[corner * 2]) + ":" +
                  std::to_string(material.textureCoordinates[corner * 2 + 1]);
        }
        line(lines, text);
      }
      else
      {
        line(lines, "          flat 0x" + hex(material.flatColour(), 6));
      }
    }

    heading(lines, "CORNERS");
    const std::size_t cornerCount = triangle ? 3 : 4;
    for (std::size_t corner = 0; corner < cornerCount; ++corner)
    {
      const std::uint16_t vertex = indices[corner];
      std::string text = std::to_string(corner) + "  v" + std::to_string(vertex);
      if (vertex < map->DAT_0035569c_sectionCRecords.size())
      {
        const auto &position = map->DAT_0035569c_sectionCRecords[vertex].position;
        text += "  " + vec(position.x, position.y, position.z);
      }
      line(lines, text);
    }

    // +0x0A, the primitive each entity's last ground sample landed on.
    heading(lines, "STANDING HERE (+0A)");
    bool anyone = false;
    for (std::size_t slot = 0; slot < entity::kEntitySlotCount; ++slot)
    {
      if (slot != 0 && entityPool_.status(slot) == entity::SlotStatus::Free)
      {
        continue;
      }
      const auto &actor = entityPool_.slot(slot);
      if (actor.groundPrimitive0a >= 0 && static_cast<std::size_t>(actor.groundPrimitive0a) == primitiveIndex)
      {
        line(lines, "slot " + std::to_string(slot) + "  type 0x" +
                        hex(static_cast<std::uint16_t>(actor.typeId00), 4));
        anyone = true;
      }
    }
    if (!anyone)
    {
      line(lines, "nobody");
    }
    return lines;
  }

} // namespace orphen::port
