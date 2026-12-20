#pragma once

// The depth of field: the picture so far, blended over itself a pixel or so to
// the side, behind a given depth.
//
//   src/FUN_002020a8.c  build and submit one pass
//   src/FUN_002000c0.c  the six calls, gated by DAT_00355657
//   src/FUN_002653a0.c  opcode 0x13B, "set_bokasi_lev"
//
// FUN_002000C0 draws DAT_00355657 of these a frame, in every game mode but the
// area map, and FUN_0022A418:284 puts the level back to 6 on every scene load.
// Each is a fan over the screen:
//
//   TEX0      the buffer being drawn into -- not the other one, which is what
//             FUN_00201A38's smear reads -- with TCC clear
//   PRIM      0x155     TRI_FAN | TME | ABE | FST
//   ALPHA_1   0x44      (Cs - Cd) * As + Cd
//   RGBAQ     A<<24 | 0x808080, the texture's own colour at alpha A
//   TEST_1    0x5000d   ZTST GEQUAL, at the GS z of `viewDepth`
//   ZBUF_1    ZMSK set
//
// and it goes into the depth bucket of that same z, among the world's
// primitives. So it runs when everything farther has been drawn, reads those
// pixels, and only covers what is farther: anything nearer is drawn after it.
// Scenery past 19 units takes all six passes and scenery at 5 units takes one.
// FUN_002000C0 submits them after FUN_002239C8 has queued the world, and a
// bucket draws last-in first, so a pass precedes its own bucket's primitives.
//
// **The GS rounds every step of this down**, the two filter blends and the
// alpha blend alike, so a pass also pulls each pixel a little toward the darkest
// of its neighbours. Over five or six passes that takes 1.5 levels off a foggy
// wall, and most of the detail that stands only a few levels clear of the fog.
// The renderer reproduces the integer arithmetic for that reason.
//
// Checked against a GS dump of s03_e006: the six fans sit at z 884, 1078, 1362,
// 1817, 2662 and 4773 with the alphas and offsets below.

#include "ported/render/original_view_projection.h"

#include <vector>

namespace orphen::ported::render
{

  // DAT_00351F84. The bucket is keyed this much nearer than the z.
  inline constexpr float kDAT_00351f84_bucketBias = 0.0399999991f;

  struct DepthBlurPass
  {
    float viewDepth = 0.0f;
    int depthBucket = 0;
    int alpha = 0; // RGBAQ's, 0x80 = 1.0
    // The pixels covered, as [left, right) and [top, bottom).
    float left = 0.0f;
    float top = 0.0f;
    float right = 0.0f;
    float bottom = 0.0f;
    // Where the GS's bilinear filter (TEX1 = 0x60) reads, relative to the pixel
    // being written: the top-left of its four texels in whole pixels of the
    // 640x224 field, and the weight toward the next one in sixteenths. y counts
    // down the screen.
    int firstTexelX = 0;
    int firstTexelY = 0;
    int weightX = 0;
    int weightY = 0;
  };

  // The passes FUN_002000C0 submits at `level`, far to near -- the order the
  // map and entity draw lists are walked in.
  std::vector<DepthBlurPass> FUN_002000c0_depthBlurPasses(int level, const ViewProjection &viewProjection);

} // namespace orphen::ported::render
