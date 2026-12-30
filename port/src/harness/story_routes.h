#pragma once

// --route: load a scene as a story moment, with the state the scenes before it
// would have left behind.
//
// A scene picks its party and its cutscene in its init and start entries, from
// event flags other scenes raised and from the scene the player came from.
// Loaded on its own it takes the default arm of all of that. A route is the
// story in order, and each moment holds what changed on the way to it, so the
// state at a moment is everything up to and including it.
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
  struct StoryMoment
  {
    std::string id;
    std::string label;
    std::string scene;
    // What opcode 0x3A answers. A battle keeps the field scene it was started
    // from here (FUN_0022B2C0 copies DAT_003551F4/F0, which a battle does not
    // write), so this is never an s14 scene.
    std::string from;
    orphen::ported::psm2::Vec3 arrival;
    std::vector<std::uint32_t> raised;
    std::vector<std::uint32_t> cleared;
  };

  struct StoryRoute
  {
    std::string id;
    std::string label;
    std::vector<StoryMoment> moments;
  };

  const std::vector<StoryRoute> &storyRoutes();

  struct StoryStart
  {
    const StoryRoute *route = nullptr;
    const StoryMoment *moment = nullptr;
    std::vector<std::uint32_t> flags; // up when the scene loads
  };

  // `spec` is <route> or <route>:<moment>. With no moment, `scene` picks the
  // first one set there. Throws with the choices when there is no such thing.
  StoryStart resolveStoryStart(std::string_view spec, std::optional<McbSceneSelection> scene);

  std::string describeStoryRoutes();

} // namespace orphen::harness
