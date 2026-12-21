#pragma once

// What the object gallery's view needs to know each frame, handed from
// runtime/object_gallery.* to the MapViewer. PC-only: the gallery has no
// counterpart in the original. See port/docs/debugging-tools.md.

#include "ported/psm2/psm2_runtime.h"

#include <cstdint>
#include <string>
#include <vector>

namespace orphen::harness
{

  struct GalleryItemView
  {
    std::int32_t typeId = 0;
    // The noun from the type's behaviour handler ("enemy", "chest"), or the
    // descriptor table it came from when the handler has no name.
    std::string name;
    // Where the camera frames it: the middle of its posed bounds, and a radius
    // that encloses them.
    orphen::ported::psm2::Vec3 centre{};
    float radius = 1.0f;
    // Where its label goes, just over its top.
    orphen::ported::psm2::Vec3 labelAt{};
    int animation = 0;
    int animationCount = 0;
    bool playing = true;
    std::uint16_t meshId = 0;
    std::uint16_t textureId = 0;
    int textureSlot = -1;
    // Why it may not look right: no texture slot left, a sprite strip, and so on.
    std::string note;
  };

  struct GalleryView
  {
    std::string scene;
    std::vector<GalleryItemView> items;
    int selected = 0;
    // Types the scene spawned that have nothing to put on the shelf, by reason.
    std::vector<std::string> skipped;
    // The whole lineup, for "show all".
    orphen::ported::psm2::Vec3 lineupCentre{};
    float lineupRadius = 1.0f;
    // The shelf's footprint and height, which "show all" fits to the view.
    float lineupHalfWidth = 1.0f;
    float lineupHalfDepth = 1.0f;
    float lineupHeight = 1.0f;
  };

} // namespace orphen::harness
