#pragma once

// The island map: the 3D model of the island, with the area's name and "Press X
// to Exit", that comes up between two scenes. It is a scene of its own,
// s12_e001, run by scene module 2.
//
//   src/FUN_0022a418.c:77-96, 416-425  the detour through it
//   src/FUN_002727d8.c                 scene -> area
//   0x00272110                         module 2 (no Ghidra function)
//   0x002722D8 / 0x00272408            its states 0 and 1 (none either)
//   src/FUN_00272760.c                 state 2, the way out
//   src/FUN_00266fc0.c, FUN_00266e50.c the snapshot held across it
//
// == When it shows ==
//
// Not a list of transitions: a table of areas. s12_e001's own map ships one
// placement record per area, holding a run of entry numbers in one section and
// where the marker stands. The map shows when the scene being left and the one
// being entered are in different records. A scene in no record never counts, so
// the ship at the start of the game shows nothing. Event flag 0x513, the field
// menu's "World Map Display" (on for a new game), has to be up.
//
// Two request bits override that. 0x4000 forces the map if the destination has
// an area; 0x8000 suppresses it.

#include "ported/psm2/psm2_runtime.h"

#include <cstdint>
#include <span>

namespace orphen::ported::scene
{
  inline constexpr int kIslandMapSection = 12;
  inline constexpr int kIslandMapEntry = 1;
  inline constexpr int kIslandMapModule = 2;
  // FUN_00228E28 reads the table at boot: archive 2 (MAP.BIN), record 0x6C.
  inline constexpr std::uint32_t kIslandMapResource = 0x6C;

  inline constexpr std::uint32_t kIslandMapOptionFlag = 0x513;
  inline constexpr std::uint32_t kRequestForceIslandMap = 0x4000;
  inline constexpr std::uint32_t kRequestNoIslandMap = 0x8000;
  // FUN_0022A418:424, the request s12_e001 itself is loaded with: fade in.
  inline constexpr std::uint32_t kIslandMapRequest = 4;
  // FUN_00272760: 0x80000 keep facing, flags and work array, 4 fade in, 2 wait
  // for the fade-out, 1 stand the lead on the staged point.
  inline constexpr std::uint32_t kIslandMapExitRequest = 0x80007;

  // Module 2 mode 0, the marker: 0x0058D120 is pool slot 10.
  inline constexpr std::size_t kIslandMarkerSlot = 10;
  inline constexpr std::int32_t kIslandMarkerType = 0x3D;
  inline constexpr std::uint16_t kIslandMarkerFlags04 = 0x4108;
  inline constexpr std::uint16_t kIslandMarkerFlags08 = 0x0040;
  inline constexpr std::uint16_t kIslandMarkerAnimation = 9;
  inline constexpr std::int8_t kIslandMarkerDepthBias = -10;
  inline constexpr float kIslandMarkerScale = 2.0f;
  // Mode 3, its light: white, half a unit above it.
  inline constexpr float kIslandMarkerLightLift = 0.5f;
  inline constexpr float kIslandMarkerLightRadius = 2.0f;
  // Mode 3's tail: the lead is undrawn and out of the physics.
  inline constexpr std::uint16_t kIslandLeadFlags04 = 0x4008;
  inline constexpr std::uint16_t kIslandLeadFlags08 = 0x0001;

  // 0x002726DC-0x00272740. Both lines are right-aligned to entry x 0x130.
  inline constexpr std::size_t kIslandNoNameMessage = 0x8C; // "No location name"
  inline constexpr std::size_t kIslandExitMessage = 0x30;   // "Press X to Exit"
  inline constexpr int kIslandTextRightEdge = 0x130;
  inline constexpr int kIslandNameY = 0xC0;
  inline constexpr int kIslandNameCell = 0x1A;
  inline constexpr int kIslandExitY = -0xA0;
  inline constexpr int kIslandExitCellWidth = 0x14;
  inline constexpr int kIslandExitCellHeight = 0x16;

  inline constexpr std::uint16_t kIslandExitPad = 0x0040; // Cross
  inline constexpr std::uint16_t kIslandExitFadeSpeed = 8;

  // FUN_002727D8. The record's bytes: +0x0C section, +0x0E how many entries,
  // +0x0F the first of them. Null when the scene is in no area.
  const orphen::ported::psm2::ObjectPlacementRecord *FUN_002727d8_area(
      std::span<const orphen::ported::psm2::ObjectPlacementRecord> DAT_00354d70_areas, int section,
      int entry);

  // FUN_0022A418:77-96.
  bool FUN_0022a418_shows_island_map(
      std::span<const orphen::ported::psm2::ObjectPlacementRecord> DAT_00354d70_areas,
      std::uint32_t DAT_003551ec_request, bool optionOn, int section, int entry,
      int previousSection, int previousEntry);

  struct IslandMapPad
  {
    std::uint16_t uGpffffb684_held = 0;
    std::uint16_t uGpffffb686_pressed = 0;
    float DAT_003555ec_cameraAngle = 0.0f;
    float DAT_003555f0_cameraMagnitude = 0.0f;
  };

  // Module 2's mode 4, dispatched on the marker's +0x60 through 0x00325770.
  class IslandMap
  {
  public:
    enum class State
    {
      Open = 0,    // 0x002722D8
      Viewing = 1, // 0x00272408
      Leaving = 2, // FUN_00272760
      Left = 3,    // 0x002727D0, nothing
    };

    void reset();

    State state() const { return state_; }
    void setState(State state) { state_ = state; }

    // State 0: aim at the island's axis at the marker's height, from the
    // marker's side.
    void open(const orphen::ported::psm2::Vec3 &marker);
    // State 1's camera half. True when Cross ends it.
    bool step(const IslandMapPad &pad, std::uint32_t DAT_003555bc_frameTicks);

    orphen::ported::psm2::Vec3 eye() const;
    const orphen::ported::psm2::Vec3 &lookAt() const { return DAT_00573748_lookAt_; }

  private:
    State state_ = State::Open;
    orphen::ported::psm2::Vec3 DAT_00573748_lookAt_{};
    float DAT_00355d54_distance_ = 0.0f;
    float DAT_00355d58_heading_ = 0.0f;
    float DAT_00355d5c_elevation_ = 0.0f;
    float DAT_00355d60_headingDrift_ = 0.0f;
    float DAT_00355d64_elevationDrift_ = 0.0f;
  };

} // namespace orphen::ported::scene
