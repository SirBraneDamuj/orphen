#pragma once

// The pool opcode 0x104 arms -- the **second** of the six pool gates at
// uGpffffad38..ad4c (DAT_00354CAC), and the rain's next-door neighbour in both
// the boot carve and the per-frame walk:
//
//   src/FUN_0021b5b8.c  0x0021B5B8  carve it: 24000 bytes, 1000 x 0x18
//   src/FUN_0021b4b8.c  0x0021B4B8  set the parameters and the live count
//   src/FUN_0021b648.c  0x0021B648  the per-frame walk: matrices, then all 1000
//   src/FUN_0021b8b0.c  0x0021B8B0  one record's three-state machine
//   src/FUN_002624d8.c  0x002624D8  opcode 0x104 itself
//
// "Snow" is this port's name, not the game's: there is no string for it. It is
// what the code draws -- a 7x7 white flake that drifts down in a slow spiral,
// settles flat, and fades. s03_e006's start entry arms it at 0x8CC with
//
//     0x104(300, 1000, 3, 2, 0, 0, -1)
//
// which FUN_002624D8 reads as count, fall, magnitude, height, rotateX, rotateZ,
// entity and hands FUN_0021B4B8 as (fall, rotateX, rotateZ, count, magnitude,
// height, entity), with fall and the two angles over DAT_00352C68 (100000).
// So: 150 flakes live (see below), fall 0.01, radius 3, height 2, camera-locked.
//
// ---- a record ------------------------------------------------------------
//
// Twenty-four bytes: a position, a spiral angle, a settle timer and a state.
// Unlike the rain's, the timer at +0x10 is a float held in the record itself,
// and +0x0C is live -- it is the spiral's phase, copied in and out of
// scratchpad word 0x7B around every step.
//
// ---- where it is ---------------------------------------------------------
//
// The same FUN_00218F40 anchor the rain takes: with no entity,
// `magnitude` units in front of the camera at eye height; with one, the
// entity's position. Then the **floor** (scratchpad word 0x7F), which the rain
// does not have:
//
//   - with an entity, FUN_00227798 under the anchor, and the anchor drops to it;
//   - with none, the anchor's own z -- **eye height**.
//
// So a camera-locked fall settles at eye level, not on the ground. That is the
// code at 0x0021B6B4-0x0021B6F4 as written.
//
// ---- the count only ever gets halfway there ------------------------------
//
// FUN_0021B4B8's growth loop is the rain's and the haze field's: `added <
// target - liveCount` with both sides moving. s03_e006 asks for 300 and gets
// 150.
//
// ---- the three states ----------------------------------------------------
//
// **0, spawn.** An angle (0..359 degrees through 2*pi/360), `frac =
// (rand%100)/100`, a radius of `frac + rand%magnitude`, a height of
// `frac + rand%height`. The angle is both where the flake starts round the
// cylinder and the phase of its spiral.
//
// **1, falling.** `z -= fall * ticks / 32`; below `-height` it respawns.
// Otherwise the angle advances by `ticks * (pi/180) / 32` -- a degree a frame --
// and x/y each step `ticks * 0.01 / 32` along it, a circle about 0.57 across.
// The four corners are a 0.025 square in the camera's view plane, through the
// pool matrix. If the **second** corner (bottom-left) is at or under the floor
// and the floor is below 64, the flake settles there, lifted by 0.01, and
// draws nothing that frame.
//
// **2, settled.** The timer advances first; past 960 ticks (30 frames) the
// record respawns and draws nothing. Otherwise a flat square on the floor,
// built from the *unturned* corner table read as (x, y), alpha
// `255 - t/960*255` truncated.
//
// ---- the sheet -----------------------------------------------------------
//
// Slot 0x20 again (texture 0x19C, FUN_00221FD8's fixed bind) and one UV box at
// DAT_003155D8 for both states: (248.4, 0.4)..(255.4, 7.4), a 7 x 7 patch.
// Packet +0x0C 0x10004580, blend mode 1, and 0xF0F0F0F0 before FUN_00207DE8's
// fold -- (120, 120, 120, 120) on the GS.

#include "ported/psm2/psm2_runtime.h"

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <vector>

namespace orphen::ported::entity
{

  // DAT_0035232C. Not the rain's fGpffff83A0: this one is 0x3FC90FD8, three
  // ulps short of pi/2.
  inline constexpr float kDAT_0035232c_halfPi = 1.570796012878418f;
  // DAT_00352330, the spiral's turn per 32 ticks: one degree.
  inline constexpr float kDAT_00352330_spinPerTick = 0.017453288659453392f;
  // DAT_00352334, the spiral's step per 32 ticks.
  inline constexpr float kDAT_00352334_swirlPerTick = 0.009999999776482582f;
  // fGpffff83C8 (0x352338), 0x40C90FD8: `deg * this / 360`.
  inline constexpr float kfGpffff83c8_twoPi = 6.283184051513672f;
  // fGpffff83CC (0x35233C). Lifts a settled flake off its floor.
  inline constexpr float kfGpffff83cc_settleLift = 0.009999999776482582f;
  inline constexpr float kSnowTickScale = 0.03125f;
  inline constexpr float kSnowSettleTicks = 960.0f;
  // 0x0021BBA8. A floor at or above this is "nothing there".
  inline constexpr float kSnowFloorSentinel = 64.0f;

  // DAT_003155B8..D4: four (x, z) pairs. Turned into the view plane while
  // falling, laid flat as (x, y) once settled.
  inline constexpr std::array<std::array<float, 2>, 4> kDAT_003155b8_corners{{
      {-0.0125f, 0.0125f},
      {-0.0125f, -0.0125f},
      {0.0125f, -0.0125f},
      {0.0125f, 0.0125f},
  }};

  // DAT_003155D8, x256 the way kRainStreakTexels are.
  inline constexpr std::array<std::array<float, 2>, 4> kSnowTexels{{
      {248.399994f, 0.400000006f},
      {248.399994f, 7.40000010f},
      {255.399994f, 7.40000010f},
      {255.399994f, 0.400000006f},
  }};

  inline constexpr int kSnowTextureSlot = 0x20;
  inline constexpr int kSnowBlendMode = 1;
  inline constexpr int kSnowDisplayListBucket = 0x1000;
  // Before the fold; a settled flake replaces the top byte with its fade.
  inline constexpr std::uint32_t kSnowColour = 0xF0F0F0F0u;

  // One entry of the pool at DAT_00355AE0.
  struct SnowParticle
  {
    // +0x00. Pool space while falling, world space once settled.
    float x00 = 0.0f;
    float y04 = 0.0f;
    float z08 = 0.0f;
    // +0x0C. The spiral's phase.
    float angle0c = 0.0f;
    // +0x10. Ticks since settling.
    float settleTicks10 = 0.0f;
    // +0x14. Negative is free; 0 spawn, 1 falling, 2 settled.
    std::int8_t state14 = -1;
  };

  struct SnowCameraFrame
  {
    float fGpffffb6d4_yaw = 0.0f;
    float fGpffffb6d8_pitch = 0.0f; // DAT_00355648
    float DAT_0058c0a8_eyeX = 0.0f;
    float DAT_0058c0ac_eyeY = 0.0f;
    float DAT_0058c0b0_eyeZ = 0.0f;
  };

  // The selected entity's +0x20/+0x24/+0x28.
  struct SnowEntityAnchor
  {
    float positionX20 = 0.0f;
    float positionY24 = 0.0f;
    float positionZ28 = 0.0f;
  };

  struct SnowQuad
  {
    std::array<orphen::ported::psm2::Vec3, 4> corners{};
    int alpha = 0xF0;
  };

  class SnowParticlePool
  {
  public:
    static constexpr std::size_t kCount = 1000;

    // FUN_0021B5B8. Every record free, the live count and the gate cleared.
    void FUN_0021b5b8_reset();

    // FUN_0021B4B8, in its own argument order. `entityIndex` is the opcode's
    // seventh expression: negative or 0x100 and above means no entity.
    void FUN_0021b4b8_arm(float fall, float rotateX, float rotateZ, int count, int magnitude,
                          int height, int entityIndex);

    // FUN_002620A8's second arm: opcode 0x100 with byte 2.
    void FUN_002620a8_clear_gate() { DAT_00354cac_gate_ = false; }

    // FUN_0021B648 plus FUN_0021B8B0. `FUN_00227798_probe` is only called when
    // `anchor` is set, and answers FUN_00227798's height -- 128 on a miss.
    void FUN_0021b648_step(std::uint32_t frameTicks,
                           const SnowCameraFrame &camera,
                           const std::optional<SnowEntityAnchor> &anchor,
                           const std::function<std::uint32_t()> &random,
                           const std::function<float(float, float, float)> &FUN_00227798_probe);

    const std::vector<SnowQuad> &drawList() const { return draws_; }
    void clearFrameDraws() { draws_.clear(); }
    int DAT_00355ac4_aliveCount() const { return live_; }
    bool DAT_00354cac_gate() const { return DAT_00354cac_gate_; }
    int DAT_00355adc_entityIndex() const { return entityIndex_; }

  private:
    std::array<SnowParticle, kCount> particles_{};
    std::vector<SnowQuad> draws_;
    int live_ = 0;                   // DAT_00355AC4
    bool DAT_00354cac_gate_ = false; // DAT_00354CAC
    float fall_ = 0.0f;              // DAT_00355AC8
    int height_ = 1;                 // DAT_00355ACC
    int magnitude_ = 1;              // DAT_00355AD0
    float rotateX_ = 0.0f;           // DAT_00355AD4
    float rotateZ_ = 0.0f;           // DAT_00355AD8
    int entityIndex_ = -1;           // DAT_00355ADC, held as a pool index
  };

} // namespace orphen::ported::entity
