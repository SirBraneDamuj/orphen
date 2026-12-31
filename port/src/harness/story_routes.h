#pragma once

// The story in order: what --route and the story map start from.
//
// A scene picks its party and its cutscene in its init and start entries, from
// event flags other scenes raised and from the scene the player came from.
// Loaded on its own it takes the default arm of all of that. A route is a
// stretch of the story, and each moment holds what changed on the way to it, so
// the state at a moment is everything up to and including it, back through the
// routes this one follows.
//
// Harness data, read out of the scene scripts (tools/scrdis). It carries only
// flags that another scene, or a later visit to the same one, reads. Inventory,
// spells and hit points are not covered.

#include "harness/disc_resource_loader.h"
#include "ported/psm2/psm2_runtime.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace orphen::harness
{
  // Where the lead lands. A warp stages a point (opcode 0x8C) or names a marked
  // floor to land in the middle of (0x8A). Neither is the scene's own default,
  // which is also how a battle starts.
  struct StoryArrival
  {
    std::optional<orphen::ported::psm2::Vec3> point;
    std::uint32_t floorMask = 0;
  };

  struct StoryMoment
  {
    std::string id;
    std::string title; // one or two words, for the map
    std::string label;
    std::string scene;
    // What opcode 0x3A answers. A battle keeps the field scene it was started
    // from here (FUN_0022B2C0 copies DAT_003551F4/F0, which a battle does not
    // write), so this is never an s14 scene.
    std::string from;
    StoryArrival arrival;
    std::vector<std::uint32_t> raised;
    std::vector<std::uint32_t> cleared;
    // A fight's: up from here on, but not while it is being fought.
    std::vector<std::uint32_t> won = {};
    // Who is leading on the way in, as an entity type. A load keeps the lead, so
    // a scene reached as someone else has to be started as them.
    std::int16_t lead = 1;

    bool battle() const { return scene.starts_with("s14"); }
  };

  struct StoryRoute
  {
    std::string id;
    std::string label;
    // The route whose last moment this one carries on from, or empty.
    std::string follows;
    // Routes whose ends also lead here. They only draw lines; the state comes
    // from `follows`.
    std::vector<std::string> joins;
    std::vector<StoryMoment> moments;
  };

  const std::vector<StoryRoute> &storyRoutes();

  // An index into storyRoutes() and that route's moments.
  struct StoryPosition
  {
    std::size_t route = 0;
    std::size_t moment = 0;

    bool operator==(const StoryPosition &) const = default;
  };

  struct StoryStart
  {
    StoryPosition at;
    const StoryRoute *route = nullptr;
    const StoryMoment *moment = nullptr;
    std::vector<std::uint32_t> flags; // up when the scene loads
  };

  StoryStart storyStartAt(StoryPosition at);

  // `spec` is <route> or <route>:<moment>. With no moment, `scene` picks the
  // first one set there. Throws with the choices when there is no such thing.
  StoryStart resolveStoryStart(std::string_view spec, std::optional<McbSceneSelection> scene);

  std::string describeStoryRoutes();

} // namespace orphen::harness
