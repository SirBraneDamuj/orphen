#include "ported/render/original_lens_flare.h"

#include <array>
#include <cmath>

namespace orphen::ported::render
{
  namespace
  {
    // DAT_00314950: eight four-byte records, read straight off the ELF.
    struct FlareElement
    {
      std::uint8_t uvSet;    // +0, index into DAT_003148D0 and DAT_00354BA0
      std::uint8_t distance; // +1, along the sun-to-centre line, /128 of twice it
      std::uint8_t size;     // +2, half-extent: size * 8 GS units wide, size * 4 tall
      std::uint8_t alpha;    // +3, of the flare strength /256; unused for element 0
    };
    constexpr std::array<FlareElement, 8> kDAT_00314950_elements{{
        {0, 0, 128, 255},
        {1, 30, 48, 140},
        {2, 36, 40, 160},
        {3, 48, 80, 100},
        {1, 80, 48, 110},
        {3, 105, 40, 100},
        {2, 116, 80, 110},
        {1, 127, 100, 100},
    }};

    // DAT_003148D0: four uv sets, stride 0x20, four (u, v) float pairs each in
    // the corner order the quad is written in. The floats are texels / 256;
    // these are the texels.
    constexpr float kDAT_003148d0_uvs[4][8] = {
        {1.0f, 193.0f, 63.0f, 193.0f, 63.0f, 255.0f, 1.0f, 255.0f},   // the sun
        {65.0f, 209.0f, 79.0f, 209.0f, 79.0f, 223.0f, 65.0f, 223.0f}, // ring
        {65.0f, 225.0f, 79.0f, 225.0f, 79.0f, 239.0f, 65.0f, 239.0f}, // ring
        {65.0f, 241.0f, 79.0f, 241.0f, 79.0f, 255.0f, 65.0f, 255.0f}, // ring
    };

    // DAT_00354BA0, static .data: the CLUT bank per uv set. The packet's
    // texture halfword is `bank << 8 | 0x2B`.
    constexpr std::array<int, 4> kDAT_00354ba0_banks{0x0F, 0x08, 0x0D, 0x0E};
    constexpr int kTextureSlot = 0x2B;

    // DAT_00351F88 (gp -0x7FE8).
    constexpr float kDAT_00351f88_falloff = 0.0213333331f;

    // FUN_002025E0's on-screen box for the projected sun, GS 12.4.
    constexpr std::int32_t kMinX = 0x2C00;
    constexpr std::int32_t kMaxX = 0xD400;
    constexpr std::int32_t kMinY = 0x3900;
    constexpr std::int32_t kMaxY = 0xC700;

    // The GS origins of the 640x224 field.
    constexpr std::int32_t kOriginX = 0x6C00;
    constexpr std::int32_t kOriginY = 0x7900;

    // FUN_00207DE8 +0x0C = 0x10008780: bit 0x8000, the additive mode.
    constexpr int kAdditive = 2;
  } // namespace

  std::optional<LensFlareSampleRect> LensFlare::FUN_002025e0_sampleRect() const
  {
    // FUN_002025E0:34-52.
    if (DAT_00354b98_sunX_ < -99)
    {
      return std::nullopt;
    }
    LensFlareSampleRect rect;
    rect.x = DAT_00354b98_sunX_ - 4;
    rect.y = DAT_00354b9c_sunY_ - 2;
    if (rect.x < 0)
    {
      rect.x = 0;
    }
    if (rect.y < 0)
    {
      rect.y = 0;
    }
    if (rect.x > 0x27B)
    {
      rect.x = 0x27B;
    }
    if (rect.y > 0xDD)
    {
      rect.y = 0xDD;
    }
    return rect;
  }

  LensFlareFrame LensFlare::FUN_002025e0_step(std::optional<int> sampledSum,
                                              const std::optional<LensFlareProjection> &sun)
  {
    LensFlareFrame frame;

    // FUN_002025E0:34-82, the read-back. Integer division in C's sense
    // throughout; every value here is non-negative, so the sra-with-bias
    // sequences the compiler emitted reduce to plain shifts.
    std::int32_t brightness = 0;
    if (DAT_00354b98_sunX_ >= -99)
    {
      brightness = sampledSum.value_or(0) / 0x60 - 0xBF;
      if (brightness < 1)
      {
        brightness = 0;
      }
      brightness = (brightness * 0xFF) >> 6;
    }

    // :83-89. The low byte of this frame's reading, averaged with last
    // frame's.
    DAT_00354b94_previousBrightness_ = DAT_00354b90_brightness_;
    const std::int32_t reading = brightness & 0xFF;
    const std::int32_t smoothed = (reading + DAT_00354b90_brightness_) / 2;
    DAT_00354b90_brightness_ = reading;

    // :101-104, FUN_0020B600 and its box.
    if (!sun.has_value() || static_cast<std::uint32_t>(sun->gsZ - 2) > 0xFFFDu ||
        sun->gsX < kMinX || sun->gsX > kMaxX || sun->gsY < kMinY || sun->gsY > kMaxY)
    {
      DAT_00354b98_sunX_ = -100;
      lastIntensity_ = 0;
      return frame;
    }
    const std::int32_t x = sun->gsX;
    const std::int32_t y = sun->gsY;

    DAT_00354b98_sunX_ = (x - kOriginX) / 16;
    DAT_00354b9c_sunY_ = (y - kOriginY) / 16;

    // :117-136. The vector to the screen centre, doubled, and the falloff.
    const std::int32_t towardCentreX = (0x8000 - x) * 2;
    const std::int32_t towardCentreY = (0x8000 - y) * 2;
    const float fx = static_cast<float>(towardCentreX);
    const float fy = static_cast<float>(towardCentreY);
    const float length = std::sqrt(fx * fx + fy * fy); // FUN_00216608
    std::int32_t intensity = 0x100 - static_cast<std::int32_t>(length * kDAT_00351f88_falloff);
    if (intensity <= 0)
    {
      lastIntensity_ = 0;
      return frame;
    }
    if (intensity >= 0x100)
    {
      intensity = 0xFF;
    }
    intensity = (intensity * smoothed) >> 8;
    lastIntensity_ = intensity;

    // :137-139.
    if (intensity > 0x6E)
    {
      frame.washAlpha = static_cast<std::uint8_t>(0x50 - ((0xFF - intensity) * 0x50) / 0x91);
    }

    // :140-210.
    for (std::size_t index = 0; index < kDAT_00314950_elements.size(); ++index)
    {
      const FlareElement &element = kDAT_00314950_elements[index];
      const std::int32_t centreX = x + (towardCentreX * element.distance) / 128;
      const std::int32_t centreY = y + (towardCentreY * element.distance) / 128;
      const std::int32_t halfWidth = element.size * 8;
      const std::int32_t halfHeight = element.size * 4;

      HudQuad quad;
      // +0x20/+0x24, +0x30/+0x34, +0x40/+0x44, +0x50/+0x54.
      const std::int32_t left = centreX - halfWidth;
      const std::int32_t right = centreX + halfWidth;
      const std::int32_t top = centreY - halfHeight;
      const std::int32_t bottom = centreY + halfHeight;
      const std::int32_t cornersX[4] = {left, left, right, right};
      const std::int32_t cornersY[4] = {top, bottom, bottom, top};
      for (int corner = 0; corner < 4; ++corner)
      {
        // HudQuad's 640x448 screen: x in sixteenths, y in eighths of a pixel
        // from the field's GS origin.
        quad.x[corner] = static_cast<float>(cornersX[corner] - kOriginX) / 16.0f;
        quad.y[corner] = static_cast<float>(cornersY[corner] - kOriginY) / 8.0f;
        quad.u[corner] = kDAT_003148d0_uvs[element.uvSet][corner * 2];
        quad.v[corner] = kDAT_003148d0_uvs[element.uvSet][corner * 2 + 1];
      }
      quad.textureSlot = kTextureSlot;
      quad.clutBank = kDAT_00354ba0_banks[element.uvSet];
      quad.blendMode = kAdditive;
      if (index == 0)
      {
        // -NAN, i.e. 0xFFFFFFFF.
        quad.color = 0xFFFFFFFFu;
        frame.sun = quad;
      }
      else
      {
        const std::uint32_t alpha = static_cast<std::uint32_t>((intensity * element.alpha) / 256);
        quad.color = (alpha << 24) | 0x00FFFFFFu;
        frame.rings.push_back(quad);
      }
    }
    return frame;
  }

} // namespace orphen::ported::render
