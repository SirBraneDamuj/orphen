#include "ported/render/original_depth_blur.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace orphen::ported::render
{
  namespace
  {
    // FUN_002000C0's arguments, in call order. Level N makes the first N calls.
    struct Call
    {
      float param_1_viewDepth;
      int param_2_alpha;
      int param_3_offsetX; // 1/16 pixel
      int param_4_offsetY;
    };
    constexpr std::array<Call, 6> kCalls{{
        {4.0f, 0x28, -20, -1},
        {7.0f, 0x32, 20, 1},
        {10.0f, 0x40, -12, -1},
        {13.0f, 0x40, 12, 1},
        {16.0f, 0x40, -4, -1},
        {19.0f, 0x40, 4, 1},
    }};

    // The quad is +/-319 by +/-111 pixels about (0x8000, 0x7FFC), and its UVs
    // run 1..639 by 1..223. That centre is a quarter line up. FUN_002020A8 has
    // a second one, 0x8004, for the other field, where FUN_002FA0E8 has moved
    // XYOFFSET half a line the other way: both come out here.
    constexpr int kCentreOffsetY = -4;

    // GS pixels sample at whole coordinates and texels are centred on halves,
    // so a fan laid exactly over the picture still reads half a texel up and
    // left. All in sixteenths.
    constexpr int kTexelCentre = 8;

    DepthBlurPass buildPass(const Call &call, int bucket)
    {
      const int offsetX = call.param_3_offsetX;
      const int offsetY = call.param_4_offsetY + kCentreOffsetY;

      DepthBlurPass pass;
      pass.viewDepth = call.param_1_viewDepth;
      pass.depthBucket = bucket;
      pass.alpha = call.param_2_alpha;
      // The first whole coordinate at or past each edge.
      const auto edge = [](int pixel, int offset) {
        return std::ceil(static_cast<float>(pixel * 16 + offset) / 16.0f);
      };
      pass.left = std::max(0.0f, edge(1, offsetX));
      pass.right = std::min(640.0f, edge(639, offsetX));
      pass.top = std::max(0.0f, edge(1, offsetY));
      pass.bottom = std::min(224.0f, edge(223, offsetY));

      const int sampleX = -offsetX - kTexelCentre;
      const int sampleY = -offsetY - kTexelCentre;
      pass.firstTexelX = static_cast<int>(std::floor(static_cast<float>(sampleX) / 16.0f));
      pass.firstTexelY = static_cast<int>(std::floor(static_cast<float>(sampleY) / 16.0f));
      pass.weightX = sampleX - pass.firstTexelX * 16;
      pass.weightY = sampleY - pass.firstTexelY * 16;
      return pass;
    }
  } // namespace

  std::vector<DepthBlurPass> FUN_002000c0_depthBlurPasses(int level, const ViewProjection &viewProjection)
  {
    std::vector<DepthBlurPass> passes;
    const int count = std::clamp(level, 0, static_cast<int>(kCalls.size()));
    // From the last call back. They are near to far, and two sharing a bucket
    // would draw the later one first.
    for (int index = count - 1; index >= 0; --index)
    {
      const Call &call = kCalls[static_cast<std::size_t>(index)];
      const int gsZ = static_cast<int>(viewProjection.screenDepth(call.param_1_viewDepth));
      if (gsZ <= 0 || gsZ >= 0x10000)
      {
        continue;
      }
      const int bucket =
          static_cast<int>(viewProjection.screenDepth(call.param_1_viewDepth - kDAT_00351f84_bucketBias)) >> 4;
      if (bucket < 4 || bucket >= 0x1000)
      {
        continue;
      }
      passes.push_back(buildPass(call, bucket));
    }
    return passes;
  }

} // namespace orphen::ported::render
