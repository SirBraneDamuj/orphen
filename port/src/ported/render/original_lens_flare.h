#pragma once

// The sun and its lens flare.
//
//   src/FUN_002025e0.c  the whole effect: read back, project, eight sprites
//   src/FUN_00261af0.c  opcode 0x99, the sun's offset from the lead
//   src/FUN_002000c0.c  :217, `if (DAT_00343A10 != -1000.0) FUN_002025e0();`,
//                       inside the not-the-area-map block beside the smear
//
// == Where the sun is ==
//
// Opcode 0x99 writes three script coordinates to DAT_00343A08..10, and
// FUN_002025E0 adds them to DAT_0058BED0 -- pool slot 0's +0x20, the lead's
// position -- every frame. So the sun walks with the player and the camera
// turning is what moves it across the screen. s03_e002's start() writes
// (-20.9, 14.75, 13.208). FUN_0022A418:345 puts DAT_00343A10 back to -1000.0
// on every scene load, FUN_00255820 does the same on the game over, and
// -1000.0 is the literal FUN_002000C0 tests, so a scene that never runs 0x99
// never runs the flare.
//
// == How it decides to show ==
//
// Not by testing depth. FUN_002025E0 opens by reading the *framebuffer* back
// -- FUN_002F9918 with FBP `(DAT_00354C2C ^ 1) * 0x8C0`, the field the player
// is looking at -- an 8x4 block at last frame's sun position (DAT_00354B98/9C,
// in pixels of the 640x224 field, minus (4, 2) and clamped). It sums r+g+b
// over the 32 pixels and turns that into a brightness:
//
//   b = sum / 0x60 - 0xBF      the mean channel, less 191
//   b = max(b, 0) * 255 >> 6   0..255
//
// then averages it with last frame's. Element 0, the sun disc, is depth tested
// against the map, so a wall in front of the sun leaves dark pixels there, the
// next frame reads them and the flare goes out. A sky bright enough without
// the disc would light it too; nothing in the code tells the two apart.
//
// == What it draws ==
//
// The sun is projected with FUN_0020B600 and has to land in a generous box
// around the screen (x 0x2C00..0xD400, y 0x3900..0xC700 in GS 12.4) with a
// depth word in 2..0xFFFF. The flare's strength falls off with distance from
// the screen centre:
//
//   I = 256 - ftoi(|((0x8000 - x) * 2, (0x8000 - y) * 2)| * 0.021333),
//       capped at 255, then I = I * brightness >> 8
//
// and eight sprites from DAT_00314950 (uv set, distance, size, alpha) go down
// the line from the sun through the centre: element i sits at
// `sun + (centre - sun) * 2 * distance / 128`, so distance 64 is the centre.
// Element 0 is the sun itself at full colour, depth word 2, bucket 2 -- after
// the backdrop and before the map, which therefore covers it. Elements 1..7
// are rings at alpha `I * a / 256`, depth word 0xFFFF, bucket 0x1009 with the
// text. All eight are additive (+0x0C = 0x10008780) and come off texture slot
// 0x2B, a 4-bit page, through the CLUT bank DAT_00354BA0 names for their uv
// set -- static data, {0x0F, 0x08, 0x0D, 0x0E}.
//
// Past I = 0x6E it also washes the screen white: FUN_0025D0E0 with alpha
// `0x50 - (0xFF - I) * 0x50 / 0x91`, blended, bucket 0x1007.

#include "ported/render/original_hud_quads.h"

#include <cstdint>
#include <optional>
#include <vector>

namespace orphen::ported::render
{

  // DAT_00343A10's "off" value. FUN_002000C0:217 compares against the float.
  inline constexpr float kLensFlareOff = -1000.0f;

  // FUN_0020B600's answer for the sun, in GS 12.4 units. Absent when the point
  // is behind the camera.
  struct LensFlareProjection
  {
    std::int32_t gsX = 0;
    std::int32_t gsY = 0;
    std::int32_t gsZ = 0;
  };

  // The block FUN_002F9918 reads: 8x4 pixels at (x, y) of the 640x224 field.
  struct LensFlareSampleRect
  {
    int x = 0;
    int y = 0;
    static constexpr int kWidth = 8;
    static constexpr int kHeight = 4;
  };

  struct LensFlareFrame
  {
    // Element 0, bucket 2. In the HudQuad's 640x448 screen.
    std::optional<HudQuad> sun;
    // Elements 1..7, bucket 0x1009, in submission order.
    std::vector<HudQuad> rings;
    // FUN_0025D0E0's alpha byte for the white wash, colour 0xFFFFFF, blended.
    std::optional<std::uint8_t> washAlpha;
  };

  class LensFlare
  {
  public:
    // Where the next FUN_002025E0 will read the frame back, or nothing when
    // DAT_00354B98 < -99 (the sun was not on screen last frame). Whoever
    // renders the frame samples this rect of the finished picture.
    std::optional<LensFlareSampleRect> FUN_002025e0_sampleRect() const;

    // One call of FUN_002025E0. `sampledSum` is r+g+b summed over the rect
    // FUN_002025e0_sampleRect named before this call (nothing when there was
    // no picture to read, which reads as black). `sun` is FUN_0020B600's
    // projection of DAT_00343A08 + the lead's position.
    LensFlareFrame FUN_002025e0_step(std::optional<int> sampledSum,
                                     const std::optional<LensFlareProjection> &sun);

    std::int32_t DAT_00354b90_brightness() const { return DAT_00354b90_brightness_; }
    std::int32_t DAT_00354b98_sunX() const { return DAT_00354b98_sunX_; }
    std::int32_t DAT_00354b9c_sunY() const { return DAT_00354b9c_sunY_; }
    // The last step's flare strength (the frame's +0x5C), for reports.
    std::int32_t lastIntensity() const { return lastIntensity_; }

  private:
    // Initial values are the ELF's .data: 0, 0, -100, -100. Nothing resets
    // them; a scene load only turns the caller off.
    std::int32_t DAT_00354b90_brightness_ = 0;
    std::int32_t DAT_00354b94_previousBrightness_ = 0;
    std::int32_t DAT_00354b98_sunX_ = -100;
    std::int32_t DAT_00354b9c_sunY_ = -100;
    std::int32_t lastIntensity_ = 0;
  };

} // namespace orphen::ported::render
