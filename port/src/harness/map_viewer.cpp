#include "harness/map_viewer.h"

#include <cstdio>
#include <cstdlib>
#include <functional>
#include <set>

#include "harness/entity_probe.h"
#include "harness/map_pick.h"

#include "ported/entity/original_hit_test.h"
#include "ported/model/psc3_skeleton.h"
#include "ported/psm2/psm2_uv_animation.h"
#include "ported/render/original_entity_draw.h"

#include <string>

#include "harness/scene_resource_tree.h"
#include "ported/psm2/decoded_psm2_loader.h"

#include "platform/gl_extensions.h"

#include <SDL_opengl.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <iterator>
#include <limits>
#include <optional>
#include <stdexcept>
#include <utility>
#include <vector>

namespace orphen::harness
{
  namespace
  {

    constexpr double kPi = 3.14159265358979323846;
    constexpr std::uint32_t kRecord80HiddenBit = 0x20;

    // Flag bit 0 is the two-sided bit. FUN_00211230:190 hands it to the VU1
    // program as a byte of its own -- `*(byte *)(packet + 9) = flags & 1` --
    // at the offset beside the vertex count and material parameters, which is
    // where a per-primitive cull toggle belongs.
    //
    // On s01_e024 exactly 32 of 1630 primitives carry it, and they are exactly
    // 16 coincident perpendicular pairs: the four hanging chains at
    // (+/-0.45, +/-4.30), four vertical segments each, built as crossed planes.
    // Nothing else in the map sets it. Culling those is what made them vanish
    // from one side.
    constexpr std::uint32_t kRecord80TwoSidedBit = 0x1;
    // Map flag 0x8000: the GS does not fog this face.
    constexpr std::uint32_t kRecord80NoFogBit = 0x8000;

    // FUN_00211230:239. Corners take their own vertex normals, not the face's.
    constexpr std::uint32_t kRecord80PerVertexNormalBit = 0x4;

    // FUN_00211230:201 hands bit 13 to the VU1 program as draw header byte 15,
    // and VU1 0x01ba branches past the entire lighting block when it is set.
    constexpr std::uint32_t kRecord80UnlitBit = 0x2000;

    // The original's frustum ends at DAT_00355628 and it fogs everything out
    // before that, so nothing needs to survive past it. The margin keeps
    // primitives whose centre is inside the draw distance but whose far
    // corners are not from being clipped by GL.
    constexpr float kFarPlaneMargin = 8.0f;
    // Far enough that no background model can reach it. The backdrop pass
    // neither tests nor writes depth, so the depth precision this costs is
    // precision nothing reads.
    constexpr float kBackgroundFarPlane = 4096.0f;
    // The fly camera's clip range. Nothing it looks at is the game's, so
    // these are only chosen to reach any map from anywhere in it.
    constexpr float kFlyCameraNearPlane = 0.05f;
    constexpr float kFlyCameraFarPlane = 2000.0f;

    // **There are two distance effects and they are not the same one.**
    //
    // The GS fog (PRIM's FGE bit) uses DAT_0035567c, which FUN_0022a418:344
    // sets to drawDistance * 0.25, and FUN_0020a2c0:514 drops the FGE bit
    // whenever that start is 5.0 or more. At the usual 32 unit draw distance
    // the start is 8.0, so GS fog is off in most maps -- including s01_e024.
    //
    // What is actually visible in the distance is a second effect, done in the
    // VU1 microprogram rather than by the GS. FUN_00209140:83-94 uploads
    // (depthOffset, depthScale, drawDistance, drawDistance - 10) and the
    // microcode attenuates vertex colours across that last band. It is
    // unconditional, which is why the greying is there when FGE fog is not.
    //
    // GL has one fog unit, so it stands in for the VU1 fade -- the band and
    // colour are the fade's, not the GS fog's.
    //
    // The band and colour themselves are per scene and arrive through
    // setFogBand / setFogColour; see PortRuntime::applySceneEnvironment.

    // GL's own fog ramps linearly in eye distance. The GS does not: the depth
    // it interpolates is the perspective term FUN_0020bd58 builds,
    // screenZ = DAT_003555a0 + DAT_003555a4 / z, so the fade is linear in 1/z
    // and piles up close to the near edge of the band. Feeding GL a fog
    // coordinate per vertex replaces its distance with that curve while leaving
    // the blend where it belongs -- after texturing, so a fogged surface washes
    // out rather than being tinted through its own texture.
    //
    // File scope because the draw path is four calls deep (drawMap ->
    // drawPrimitive -> emitTexturedVertex -> emitVertex) and immediate-mode GL
    // is already a single global state machine.
    struct VertexFogState
    {
      bool active = false;
      // Row of the modelview that yields eye-space depth, GL column-major.
      float depthRow[4] = {0.0f, 0.0f, 0.0f, 0.0f};
      float inverseNear = 0.0f;
      float inverseSpan = 0.0f;
    };

    VertexFogState g_vertexFog;

    // Set for the duration of render(), the same way g_vertexFog is: the draw
    // helpers are free functions and lambdas well below the MapViewer instance,
    // and threading the block through every one of them buys nothing.
    const orphen::ported::render::SceneLighting *g_sceneLighting = nullptr;

    // ------------------------------------------- the framebuffer material slot
    //
    // **Map material slot type 9 is not texture page 9.** FUN_00211230:180 and
    // FUN_0020A2C0:557 both special-case it before the packet is built: the
    // type is rewritten to 0x3D, the packet's mode byte becomes 0x11, and byte
    // 7 becomes primitive flag bit 2. 0x3D is past the end of DAT_003429A8,
    // which holds 49 slots, so it names no page at all -- it is a sentinel, and
    // FUN_0022C3D8 folds the other spelling of it (0x0F) onto 9 on the way in.
    //
    // A GS dump of s14_e002 says what the sentinel does. Every one of these
    // draws carries:
    //
    //   TEX0   TBP = <the other framebuffer> + 672, TBW 10, PSMCT24, 512x128,
    //          TFX 0 (modulate)
    //   TEX1   bilinear both ways
    //   ALPHA  A=Cs B=0 C=As D=Cd -- additive, scaled by the vertex alpha
    //   ZBUF   ZMSK 1, no depth write
    //
    // FRAME alternates between TBP 0 and TBP 2240 and the draws sample 672 and
    // 2912, so the page it reads is always **the buffer being displayed** --
    // last frame's picture. 672 TBP units at FBW 10 is page 21, which is page
    // row 2 column 1, so the window starts at pixel (64, 64) of a 640x224
    // frame.
    //
    // So these primitives are the underwater murk, and they take their colour
    // from the frame before. The port already keeps that picture for
    // FUN_00201A38's smear; this points the map path at the same texture.
    struct FramebufferSlotSource
    {
      unsigned int texture = 0;
      // The captured rectangle inside the power-of-two texture.
      float usedU = 1.0f;
      float usedV = 1.0f;
    };
    FramebufferSlotSource g_framebufferSlot;

    // The GS window, as a fraction of the 640x224 frame the game renders.
    inline constexpr float kFramebufferSlotOriginU = 64.0f / 640.0f;
    inline constexpr float kFramebufferSlotOriginV = 64.0f / 224.0f;
    inline constexpr float kFramebufferSlotSpanU = 512.0f / 640.0f;
    inline constexpr float kFramebufferSlotSpanV = 128.0f / 224.0f;

    // ------------------------------------------------- the shine pass, 0x3E
    //
    // **The framebuffer is only one of the two things slot 0x3E can be.**
    // FUN_00200E38:75-83 refills GS register block 0x3D every frame:
    //
    //   cGpffffb6f0 == 0  -> a copy of block 9, the map's page 9
    //   cGpffffb6f0 != 0  -> the displayed framebuffer, the window above
    //
    // and opcode 0xDA is the only script writer of that byte. s14_e002 sets it
    // to 1 (the murk reads last frame's picture); s03_e006 sets it to 0, and
    // its ice draws a reflection sheet off page 9 -- TBP 8100 in a GS dump of
    // the rock in front of the arrival point, where the port drew the rock's
    // own bound texture.
    //
    // Both the map's type 9 and a PSC3 subdraw's selector 0xF land here, and
    // both make VU1 take the environment-map branch at 0x00E7 (header byte 6 ==
    // 0x3E), which **replaces** the texture coordinate. See
    // vu1_00e7_shineCoordinate.
    struct ShinePass
    {
      // DAT_0058BC80 and DAT_0058BCC0, VU1 mem[4..6] and mem[0..3].
      const orphen::ported::render::ViewProjection *camera = nullptr;
      std::uint8_t cGpffffb6f0 = 0;
      // VU1 mem[0x2A9]: the map's UV-animation track 1, in texels. The branch
      // loads `mem[0x2A8 + header byte 7]` into vf24 for every vertex, and
      // header byte 7 is 1 on exactly the primitives that take the constant-
      // offset arm below.
      float track1U = 0.0f;
      float track1V = 0.0f;
      // Global slot 9, for cGpffffb6f0 == 0.
      unsigned int slot9Texture = 0;
    };
    ShinePass g_shine;

    // VU1 0x00E7..0x0111, one vertex of a 0x3E pass. `normal` is in game space
    // and already in the packet's units -- each component `trunc(f * 126)`,
    // rotated by the bone on the entity path (qw1.z == 1) and not on the map's.
    // `perVertexNormal` is header byte 7: primitive flag 0x8 on an entity
    // (FUN_00212058:204), 0x4 on the map (FUN_00211230:184).
    //
    //   n'  = normal through the view matrix's rotation, x and y only
    //   st  = n' * |n'| * 2e-5
    //   st += per-vertex normal ? (mem[0x2A9] - (31000, 32000)) * (1e-5, -1e-5)
    //       : cGpffffb6f0 == 0 ? (screen - (32768, 32768)) * (1e-4, -1e-4)
    //       :                    (screen - (30800, 32500)) * (2e-4, -4e-4)
    //   st += (0.1, 0.43)
    //
    // `screen` is the vertex's projected GS position, 12.4 with 32768 at the
    // centre, divided by max(w, 0.01). The branch rejoins at 0x0169, past the
    // 0x0168 MULq, so the coordinate goes out with Q = 1 -- unlike every other
    // pass it is not perspective-divided.
    std::pair<float, float> vu1_00e7_shineCoordinate(const orphen::ported::psm2::Vec3 &normal,
                                                     const orphen::ported::psm2::Vec3 &gamePosition,
                                                     bool perVertexNormal)
    {
      if (g_shine.camera == nullptr)
      {
        return {0.0f, 0.0f};
      }
      const auto &view = g_shine.camera->view;
      const float nx = normal.x * view.at(0, 0) + normal.y * view.at(1, 0) + normal.z * view.at(2, 0);
      const float ny = normal.x * view.at(0, 1) + normal.y * view.at(1, 1) + normal.z * view.at(2, 1);
      float s = nx * std::fabs(nx) * 1.99999995e-05f;
      float t = ny * std::fabs(ny) * 1.99999995e-05f;

      float offsetS = 0.0f;
      float offsetT = 0.0f;
      if (perVertexNormal)
      {
        offsetS = (g_shine.track1U - 31000.0f) * 9.99999975e-06f;
        offsetT = (g_shine.track1V - 32000.0f) * -9.99999975e-06f;
      }
      else
      {
        const auto &vp = g_shine.camera->viewProjection;
        const float x = gamePosition.x * vp.at(0, 0) + gamePosition.y * vp.at(1, 0) +
                        gamePosition.z * vp.at(2, 0) + vp.at(3, 0);
        const float y = gamePosition.x * vp.at(0, 1) + gamePosition.y * vp.at(1, 1) +
                        gamePosition.z * vp.at(2, 1) + vp.at(3, 1);
        const float w = std::max(gamePosition.x * vp.at(0, 3) + gamePosition.y * vp.at(1, 3) +
                                     gamePosition.z * vp.at(2, 3) + vp.at(3, 3),
                                 0.01f);
        const float q = 1.0f / w;
        const float screenX = x * q;
        const float screenY = y * q;
        if (g_shine.cGpffffb6f0 == 0)
        {
          offsetS = (screenX - 32768.0f) * 9.99999975e-05f;
          offsetT = (screenY - 32768.0f) * -9.99999975e-05f;
        }
        else
        {
          offsetS = (screenX - 30800.0f) * 1.99999995e-04f;
          offsetT = (screenY - 32500.0f) * -3.99999990e-04f;
        }
      }
      s += offsetS;
      t += offsetT;
      return {s + 0.100000001f, t + 0.430000007f};
    }

    // Section E byte 8 == 9 after FUN_0022C3D8's 0x0F fold: the 0x3E pass.
    bool isShineSlot(const orphen::ported::psm2::MaterialSlot &slot)
    {
      return slot.type == 0x09;
    }

    // Whether the 0x3E pass is reading last frame's picture this frame.
    bool shineReadsFramebuffer()
    {
      return g_shine.cGpffffb6f0 != 0;
    }

    // A shine coordinate placed on whichever texture block 0x3D holds. The
    // framebuffer window is 512x128 at (64, 64) of the frame, and the capture
    // only fills part of its power-of-two texture.
    std::pair<float, float> placeShineCoordinate(std::pair<float, float> st)
    {
      if (!shineReadsFramebuffer())
      {
        return st;
      }
      return {(kFramebufferSlotOriginU + st.first * kFramebufferSlotSpanU) * g_framebufferSlot.usedU,
              (kFramebufferSlotOriginV + st.second * kFramebufferSlotSpanV) * g_framebufferSlot.usedV};
    }

    unsigned int shineTexture()
    {
      return shineReadsFramebuffer() ? g_framebufferSlot.texture : g_shine.slot9Texture;
    }

    // Entity +0x134 for the model currently being drawn, on the 0x80 = 1.0
    // scale. 1.0 is the not-fading case, which is what a zero +0x134 means --
    // FUN_0020c810:142 substitutes 0x80 for it.
    //
    // **It is a ceiling, not a multiplier.** VU1 0x01EF and 0x0220 both take
    // MINI(alpha, fade), so a half-alpha pass is untouched until the fade drops
    // below half.
    float g_entityFadeAlpha = 1.0f;

    // Set only while a diagnostic run is collecting, so --gleam-report can
    // report the specular pass's dot products and normal lengths without
    // needing a second traversal.
    std::vector<orphen::harness::GleamProbe> *g_gleamProbes = nullptr;

    // MapViewer::entityDrawProbes_ for the frame being drawn, and the entry of
    // the model currently being drawn. Always on: one entry per model and a few
    // increments per pass, for the snapshot to read afterwards.
    std::vector<orphen::harness::EntityDrawProbe> *g_entityDrawProbes = nullptr;
    orphen::harness::EntityDrawProbe *g_currentDrawProbe = nullptr;

    // Set for the duration of render() when a --frame-stats run is collecting.
    // Null on every other run, so the counter sites below are a predicted
    // not-taken branch rather than work.
    orphen::harness::RenderStats *g_renderStats = nullptr;

    // --map-no-blend: force every map primitive back to the opaque path, so the
    // ABE block can be A/B'd against the way this drew before it was ported.
    bool g_mapBlendDisabled = false;

    // --map-base-slot: draw only material slot 0, the way this drew before
    // FUN_00211230's slot loop was ported. The same A/B handle as above.
    bool g_mapBaseSlotOnly = false;

    // --entity-bound-texture: draw every textured PSC3 pass with the entity's
    // bound slot, ignoring the subdraw's own selector, the way this drew before
    // FUN_00212058's byte-6 block was ported.
    bool g_entityBoundTextureOnly = false;

    // MapViewer::clutBankTexture, for the free-standing model draw. A PSC3 pass
    // on a slot at or above 0x18 is a 4-bit page and has to be read through a
    // CLUT bank; the 8-bit page in slotTextures is not what the GS samples.
    std::function<unsigned int(int, int)> g_clutBankTexture;

    // Wall-clock for one render phase, added to `sink` on scope exit. Coarse by
    // design -- see RenderStats.
    class PhaseTimer
    {
    public:
      explicit PhaseTimer(std::uint64_t *sink)
          : sink_(sink), start_(sink != nullptr ? std::chrono::steady_clock::now()
                                                : std::chrono::steady_clock::time_point{})
      {
      }
      ~PhaseTimer()
      {
        if (sink_ != nullptr)
        {
          *sink_ += static_cast<std::uint64_t>(
              std::chrono::duration_cast<std::chrono::microseconds>(
                  std::chrono::steady_clock::now() - start_)
                  .count());
        }
      }
      PhaseTimer(const PhaseTimer &) = delete;
      PhaseTimer &operator=(const PhaseTimer &) = delete;

    private:
      std::uint64_t *sink_;
      std::chrono::steady_clock::time_point start_;
    };

    // amount = (1/near - 1/z) / (1/near - 1/far), clamped: 0 at the band's near
    // edge, 1 at the far edge. applyFogState sets GL_FOG_START 0 and
    // GL_FOG_END 1, so GL's linear ramp passes this straight through.
    // 0 at the near edge of the band, 1 at the far edge. VU1 0x01e1 derives the
    // entity's per-vertex alpha from the same curve with its own near/far pair
    // (fGpffffb70c / fGpffffb710), which in s01_e024 is the same 8..32 the fog
    // uses -- so `1 - fogAmountAt()` is that alpha, scaled to 0..1.
    float fogAmountAt(float x, float y, float z)
    {
      if (!g_vertexFog.active)
      {
        return 0.0f;
      }
      const float depth = g_vertexFog.depthRow[0] * x + g_vertexFog.depthRow[1] * y +
                          g_vertexFog.depthRow[2] * z + g_vertexFog.depthRow[3];
      float amount = 0.0f;
      if (depth > 0.0f)
      {
        amount = (g_vertexFog.inverseNear - 1.0f / depth) * g_vertexFog.inverseSpan;
      }
      return std::clamp(amount, 0.0f, 1.0f);
    }

    // VU1 0x01E1..0x01E7: the other half of the fog. `F = clamp(A/z + B, 0, 255)`
    // is both the GS fog coefficient and, for any pass on register blocks 1..3
    // or any fading one, a ceiling on the vertex alpha. Block 0 skips the FTOI
    // at 0x01E7 and keeps its authored alpha.
    //
    // The additive passes are why it matters. GS fog turns the source colour
    // into the fog colour, and adding fog colour *brightens* what is behind it;
    // only this ceiling takes a distant shine or glow layer down to nothing.
    // 255 over the GS's 0x80 = 1.0, so a full-alpha pass holds until F is half
    // gone and a fainter one for longer.
    float fogCeilingAlpha(float alpha, float fogAmount)
    {
      return std::min(alpha, (1.0f - fogAmount) * 255.0f / 128.0f);
    }

    // Immediate mode costs four GL calls per vertex -- glTexCoord2f, glColor4f,
    // glFogCoordf, glVertex3f -- and s01_e024 emits roughly 59,000 vertices a
    // frame between the map, the models and the specular pass. That is about
    // 205,000 driver calls per frame, and it measured as the entire frame
    // budget: the total pinned at 16.6 ms no matter which call the stall
    // happened to surface in. Removing a 7 ms glGetFloatv did not make the
    // frame faster, it just moved the 7 ms into the next call that filled the
    // queue, which is the signature of being submission-bound rather than slow
    // at any one thing.
    //
    // Vertex arrays are the fixed-function answer: pack the vertices into a CPU
    // buffer and hand GL one glDrawArrays per state change. No shaders, no VBOs
    // and nothing newer than GL 1.1 except the fog-coord pointer, which is
    // resolved next to glFogCoordf and falls back to GL's own eye-distance fog
    // when the driver has neither.
    //
    // Draw order is preserved exactly. The buffer is flushed wherever glEnd
    // used to be -- on every blend-mode change, texture bind and pass boundary
    // -- so the sequence of primitives reaching the GS-equivalent is unchanged.
    struct DrawVertex
    {
      float position[3];
      float texCoord[2];
      float colour[4];
      float fogCoord;
    };

    // Reused across frames and across all three draw paths, so the per-frame
    // allocation is one growth to the high-water mark and nothing after.
    std::vector<DrawVertex> g_batchVertices;

    // What the accumulated vertices need switched on when they go out. Tracked
    // rather than inferred so a batch with no texture does not leave the
    // texture-coordinate array enabled for the next one.
    bool g_batchTextured = false;

    // The GS's texture function is `(Ct * Cv) >> 7`: a vertex colour of 0x80 is
    // x1.0 and 0xFF is x1.99, so the GS can *brighten* a texel. GL_MODULATE
    // clamps both operands to 1.0 and can only darken, which quietly halved
    // every authored over-bright colour. GL_COMBINE with GL_RGB_SCALE 2 gets
    // that octave back: the emit sides divide by 256 rather than 128, so the
    // vertex colour always lands inside [0, 1) and the texture unit puts the
    // factor of two back afterwards.
    //
    // s01_e012's lantern is the case that found it. The light-pool decals on
    // the wall are drawn unlit with an authored corner colour of
    // (254, 155, 122) -- x1.98 -- and clamping to x1.0 halved the pool. The GS
    // dump has 26 draws out of 3556 carrying a channel above 128, so this is a
    // narrow correction and not a global brightness change.
    //
    // Alpha is deliberately left alone: GL_MODULATE's alpha was Ct.a * Cv.a and
    // the combiner reproduces exactly that at GL_ALPHA_SCALE 1. The port's
    // alpha is already a plain 0..1 rather than the GS's 0..128, and rescaling
    // it is a separate change.
    void applyGsTextureEnv(bool textured)
    {
      namespace gl = orphen::port::gl;
      if (!textured)
      {
        glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
        return;
      }
      glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, static_cast<GLint>(gl::kCombine));
      glTexEnvi(GL_TEXTURE_ENV, static_cast<GLenum>(gl::kCombineRgb), GL_MODULATE);
      glTexEnvi(GL_TEXTURE_ENV, static_cast<GLenum>(gl::kSource0Rgb), GL_TEXTURE);
      glTexEnvi(GL_TEXTURE_ENV, static_cast<GLenum>(gl::kSource1Rgb),
                static_cast<GLint>(gl::kPrimaryColor));
      glTexEnvi(GL_TEXTURE_ENV, static_cast<GLenum>(gl::kCombineAlpha), GL_MODULATE);
      glTexEnvi(GL_TEXTURE_ENV, static_cast<GLenum>(gl::kSource0Alpha), GL_TEXTURE);
      glTexEnvi(GL_TEXTURE_ENV, static_cast<GLenum>(gl::kSource1Alpha),
                static_cast<GLint>(gl::kPrimaryColor));
      glTexEnvf(GL_TEXTURE_ENV, static_cast<GLenum>(gl::kRgbScale), 2.0f);
      glTexEnvf(GL_TEXTURE_ENV, static_cast<GLenum>(gl::kAlphaScale), 1.0f);
    }

    void batchReset(bool textured)
    {
      g_batchVertices.clear();
      g_batchTextured = textured;
      applyGsTextureEnv(textured);
    }

    void batchPush(const orphen::ported::psm2::Vec3 &position,
                   float u, float v,
                   const float colour[4],
                   float fogCoord)
    {
      DrawVertex &vertex = g_batchVertices.emplace_back();
      vertex.position[0] = position.x;
      vertex.position[1] = position.y;
      vertex.position[2] = position.z;
      vertex.texCoord[0] = u;
      vertex.texCoord[1] = v;
      vertex.colour[0] = colour[0];
      vertex.colour[1] = colour[1];
      vertex.colour[2] = colour[2];
      vertex.colour[3] = colour[3];
      vertex.fogCoord = fogCoord;
    }

    // One draw call for everything accumulated since the last flush. Leaves the
    // client-state switches off on the way out, because the debug overlay and
    // the HUD still draw in immediate mode and a stale enabled array would make
    // GL read vertices out of a buffer they know nothing about.
    void batchFlush()
    {
      if (g_batchVertices.empty())
      {
        return;
      }

      const DrawVertex *base = g_batchVertices.data();
      const GLsizei stride = static_cast<GLsizei>(sizeof(DrawVertex));

      glEnableClientState(GL_VERTEX_ARRAY);
      glVertexPointer(3, GL_FLOAT, stride, &base->position[0]);
      glEnableClientState(GL_COLOR_ARRAY);
      glColorPointer(4, GL_FLOAT, stride, &base->colour[0]);
      if (g_batchTextured)
      {
        glEnableClientState(GL_TEXTURE_COORD_ARRAY);
        glTexCoordPointer(2, GL_FLOAT, stride, &base->texCoord[0]);
      }
      const bool fogged = g_vertexFog.active && orphen::port::gl::hasFogCoordPointer();
      if (fogged)
      {
        glEnableClientState(orphen::port::gl::kFogCoordinateArray);
        orphen::port::gl::fogCoordPointer(stride, &base->fogCoord);
      }

      glDrawArrays(GL_TRIANGLES, 0, static_cast<GLsizei>(g_batchVertices.size()));

      glDisableClientState(GL_VERTEX_ARRAY);
      glDisableClientState(GL_COLOR_ARRAY);
      if (g_batchTextured)
      {
        glDisableClientState(GL_TEXTURE_COORD_ARRAY);
      }
      if (fogged)
      {
        glDisableClientState(orphen::port::gl::kFogCoordinateArray);
      }

      g_batchVertices.clear();
    }

    void emitFogCoord(float x, float y, float z)
    {
      if (!g_vertexFog.active)
      {
        return;
      }
      const float depth = g_vertexFog.depthRow[0] * x + g_vertexFog.depthRow[1] * y +
                          g_vertexFog.depthRow[2] * z + g_vertexFog.depthRow[3];
      // Behind the eye 1/z has the wrong sign, and the limit approaching the
      // eye from in front is 0 anyway, so clamp that side to unfogged. A
      // triangle straddling the near plane then interpolates from 0 rather
      // than jumping to full fog at the camera.
      float amount = 0.0f;
      if (depth > 0.0f)
      {
        amount = (g_vertexFog.inverseNear - 1.0f / depth) * g_vertexFog.inverseSpan;
      }
      orphen::port::gl::fogCoord(std::clamp(amount, 0.0f, 1.0f));
    }

    std::vector<std::uint8_t> readBinaryFile(const std::filesystem::path &path)
    {
      std::ifstream file(path, std::ios::binary);
      if (!file)
      {
        throw std::runtime_error("failed to open PSM2 file: " + path.string());
      }

      return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
    }

    orphen::ported::psm2::Vec3 toViewerSpace(const orphen::ported::psm2::Vec3 &position)
    {
      return {position.x, position.z, -position.y};
    }

    orphen::ported::psm2::Vec3 viewerSubtract(const orphen::ported::psm2::Vec3 &left, const orphen::ported::psm2::Vec3 &right)
    {
      return {left.x - right.x, left.y - right.y, left.z - right.z};
    }

    orphen::ported::psm2::Vec3 cross(const orphen::ported::psm2::Vec3 &left, const orphen::ported::psm2::Vec3 &right)
    {
      return {left.y * right.z - left.z * right.y,
              left.z * right.x - left.x * right.z,
              left.x * right.y - left.y * right.x};
    }

    orphen::ported::psm2::Vec3 normalize(const orphen::ported::psm2::Vec3 &value)
    {
      const float length = std::sqrt(value.x * value.x + value.y * value.y + value.z * value.z);
      if (length <= std::numeric_limits<float>::epsilon())
      {
        return {};
      }
      return {value.x / length, value.y / length, value.z / length};
    }

    float viewerDistance(const orphen::ported::psm2::Vec3 &left, const orphen::ported::psm2::Vec3 &right)
    {
      const auto delta = viewerSubtract(left, right);
      return std::sqrt(delta.x * delta.x + delta.y * delta.y + delta.z * delta.z);
    }

    struct ViewerGroundBasis
    {
      orphen::ported::psm2::Vec3 right{};
      orphen::ported::psm2::Vec3 forward{};
    };

    ViewerGroundBasis viewerGroundBasis(float yawDegrees)
    {
      const float yawRadians = yawDegrees * static_cast<float>(kPi / 180.0);
      return {{std::cos(yawRadians), 0.0f, -std::sin(yawRadians)},
              {std::sin(yawRadians), 0.0f, std::cos(yawRadians)}};
    }

    void setPerspective(int framebufferWidth, int framebufferHeight, float verticalFovDegrees, float farPlaneHint)
    {
      const double safeHeight = static_cast<double>(std::max(framebufferHeight, 1));
      const double aspect = static_cast<double>(std::max(framebufferWidth, 1)) / safeHeight;
      const double nearPlane = 0.1;
      const double farPlane = std::max(1000.0, static_cast<double>(farPlaneHint));
      const double verticalFovRadians = std::clamp(static_cast<double>(verticalFovDegrees), 30.0, 100.0) * kPi / 180.0;
      const double top = std::tan(verticalFovRadians * 0.5) * nearPlane;
      const double right = top * aspect;

      glMatrixMode(GL_PROJECTION);
      glLoadIdentity();
      glFrustum(-right, right, -top, top, nearPlane, farPlane);
    }

    void applyCamera(const orphen::ported::psm2::Vec3 &target, float distance, float yawDegrees, float pitchDegrees)
    {
      glMatrixMode(GL_MODELVIEW);
      glLoadIdentity();
      glTranslatef(0.0f, 0.0f, -distance);
      glRotatef(pitchDegrees, 1.0f, 0.0f, 0.0f);
      glRotatef(yawDegrees, 0.0f, 1.0f, 0.0f);
      glTranslatef(-target.x, -target.y, -target.z);
    }

    void applyLookAtCamera(const orphen::ported::psm2::Vec3 &eye, const orphen::ported::psm2::Vec3 &target)
    {
      glMatrixMode(GL_MODELVIEW);
      glLoadIdentity();

      orphen::ported::psm2::Vec3 forward = normalize(viewerSubtract(target, eye));
      if (forward.x == 0.0f && forward.y == 0.0f && forward.z == 0.0f)
      {
        forward = {0.0f, 0.0f, -1.0f};
      }

      const orphen::ported::psm2::Vec3 worldUp{0.0f, 1.0f, 0.0f};
      orphen::ported::psm2::Vec3 right = normalize(cross(forward, worldUp));
      if (right.x == 0.0f && right.y == 0.0f && right.z == 0.0f)
      {
        right = {1.0f, 0.0f, 0.0f};
      }
      const orphen::ported::psm2::Vec3 up = cross(right, forward);

      const GLfloat viewMatrix[16] = {
          right.x, up.x, -forward.x, 0.0f,
          right.y, up.y, -forward.y, 0.0f,
          right.z, up.z, -forward.z, 0.0f,
          0.0f, 0.0f, 0.0f, 1.0f};

      glMultMatrixf(viewMatrix);
      glTranslatef(-eye.x, -eye.y, -eye.z);
    }

    void drawGrid(float radius)
    {
      const int lineCount = 20;
      const float gridRadius = std::max(radius, 10.0f);
      const float step = gridRadius / static_cast<float>(lineCount / 2);

      glLineWidth(1.0f);
      glBegin(GL_LINES);

      glColor3f(0.16f, 0.18f, 0.18f);
      for (int lineIndex = -lineCount; lineIndex <= lineCount; ++lineIndex)
      {
        const float coordinate = static_cast<float>(lineIndex) * step;
        glVertex3f(coordinate, 0.0f, -gridRadius);
        glVertex3f(coordinate, 0.0f, gridRadius);
        glVertex3f(-gridRadius, 0.0f, coordinate);
        glVertex3f(gridRadius, 0.0f, coordinate);
      }

      glColor3f(0.75f, 0.18f, 0.16f);
      glVertex3f(-gridRadius, 0.0f, 0.0f);
      glVertex3f(gridRadius, 0.0f, 0.0f);

      glColor3f(0.16f, 0.56f, 0.82f);
      glVertex3f(0.0f, 0.0f, -gridRadius);
      glVertex3f(0.0f, 0.0f, gridRadius);

      glEnd();
    }

    orphen::ported::psm2::Vec3 glyphPoint(const orphen::ported::psm2::Vec3 &origin,
                                          const orphen::ported::psm2::Vec3 &horizontalAxis,
                                          const orphen::ported::psm2::Vec3 &verticalAxis,
                                          float horizontalScale,
                                          float verticalScale)
    {
      return {origin.x + horizontalAxis.x * horizontalScale + verticalAxis.x * verticalScale,
              origin.y + horizontalAxis.y * horizontalScale + verticalAxis.y * verticalScale,
              origin.z + horizontalAxis.z * horizontalScale + verticalAxis.z * verticalScale};
    }

    void emitStrokeSegment(const orphen::ported::psm2::Vec3 &origin,
                           const orphen::ported::psm2::Vec3 &horizontalAxis,
                           const orphen::ported::psm2::Vec3 &verticalAxis,
                           float startHorizontal,
                           float startVertical,
                           float endHorizontal,
                           float endVertical)
    {
      const auto start = glyphPoint(origin, horizontalAxis, verticalAxis, startHorizontal, startVertical);
      const auto end = glyphPoint(origin, horizontalAxis, verticalAxis, endHorizontal, endVertical);
      glVertex3f(start.x, start.y, start.z);
      glVertex3f(end.x, end.y, end.z);
    }

    void drawStrokeGlyph(char glyph,
                         const orphen::ported::psm2::Vec3 &origin,
                         const orphen::ported::psm2::Vec3 &horizontalAxis,
                         const orphen::ported::psm2::Vec3 &verticalAxis)
    {
      glBegin(GL_LINES);
      switch (glyph)
      {
      case 'X':
        emitStrokeSegment(origin, horizontalAxis, verticalAxis, -1.0f, -1.0f, 1.0f, 1.0f);
        emitStrokeSegment(origin, horizontalAxis, verticalAxis, -1.0f, 1.0f, 1.0f, -1.0f);
        break;
      case 'Y':
        emitStrokeSegment(origin, horizontalAxis, verticalAxis, -1.0f, 1.0f, 0.0f, 0.0f);
        emitStrokeSegment(origin, horizontalAxis, verticalAxis, 1.0f, 1.0f, 0.0f, 0.0f);
        emitStrokeSegment(origin, horizontalAxis, verticalAxis, 0.0f, 0.0f, 0.0f, -1.0f);
        break;
      case 'Z':
        emitStrokeSegment(origin, horizontalAxis, verticalAxis, -1.0f, 1.0f, 1.0f, 1.0f);
        emitStrokeSegment(origin, horizontalAxis, verticalAxis, 1.0f, 1.0f, -1.0f, -1.0f);
        emitStrokeSegment(origin, horizontalAxis, verticalAxis, -1.0f, -1.0f, 1.0f, -1.0f);
        break;
      default:
        break;
      }
      glEnd();
    }

    void drawOriginAxisIndicator(float cameraDistance)
    {
      const float axisLength = std::clamp(cameraDistance * 0.18f, 0.5f, 8.0f);
      const float arrowSize = axisLength * 0.12f;
      const float labelOffset = axisLength + axisLength * 0.22f;
      const float labelSize = axisLength * 0.08f;

      glDisable(GL_TEXTURE_2D);
      glBindTexture(GL_TEXTURE_2D, 0);
      glLineWidth(3.0f);

      glBegin(GL_LINES);

      // Game +X -> viewer +X.
      glColor3f(0.95f, 0.18f, 0.12f);
      glVertex3f(0.0f, 0.0f, 0.0f);
      glVertex3f(axisLength, 0.0f, 0.0f);
      glVertex3f(axisLength, 0.0f, 0.0f);
      glVertex3f(axisLength - arrowSize, arrowSize, 0.0f);
      glVertex3f(axisLength, 0.0f, 0.0f);
      glVertex3f(axisLength - arrowSize, -arrowSize, 0.0f);

      // Game +Y -> viewer -Z.
      glColor3f(0.12f, 0.42f, 1.0f);
      glVertex3f(0.0f, 0.0f, 0.0f);
      glVertex3f(0.0f, 0.0f, -axisLength);
      glVertex3f(0.0f, 0.0f, -axisLength);
      glVertex3f(arrowSize, 0.0f, -axisLength + arrowSize);
      glVertex3f(0.0f, 0.0f, -axisLength);
      glVertex3f(-arrowSize, 0.0f, -axisLength + arrowSize);

      // Game +Z -> viewer +Y (up).
      glColor3f(0.22f, 0.88f, 0.24f);
      glVertex3f(0.0f, 0.0f, 0.0f);
      glVertex3f(0.0f, axisLength, 0.0f);
      glVertex3f(0.0f, axisLength, 0.0f);
      glVertex3f(arrowSize, axisLength - arrowSize, 0.0f);
      glVertex3f(0.0f, axisLength, 0.0f);
      glVertex3f(-arrowSize, axisLength - arrowSize, 0.0f);

      glEnd();

      glColor3f(0.95f, 0.18f, 0.12f);
      drawStrokeGlyph('X', {labelOffset, 0.0f, 0.0f}, {0.0f, 0.0f, labelSize}, {0.0f, labelSize, 0.0f});
      glColor3f(0.12f, 0.42f, 1.0f);
      drawStrokeGlyph('Y', {0.0f, 0.0f, -labelOffset}, {labelSize, 0.0f, 0.0f}, {0.0f, labelSize, 0.0f});
      glColor3f(0.22f, 0.88f, 0.24f);
      drawStrokeGlyph('Z', {0.0f, labelOffset, 0.0f}, {labelSize, 0.0f, 0.0f}, {0.0f, 0.0f, -labelSize});

      glLineWidth(1.0f);
    }

    void drawLeadPlayer(const orphen::port::PlayerViewState &player)
    {
      glDisable(GL_TEXTURE_2D);
      glBindTexture(GL_TEXTURE_2D, 0);
      glLineWidth(3.0f);

      if (player.groundHit.has_value())
      {
        glColor3f(1.0f, 0.86f, 0.18f);
        glBegin(GL_LINE_LOOP);
        for (const auto &vertex : player.groundHit->vertices)
        {
          const auto viewerVertex = toViewerSpace(vertex);
          glVertex3f(viewerVertex.x, viewerVertex.y + 0.05f, viewerVertex.z);
        }
        glEnd();
      }

      const auto foot = toViewerSpace(player.position);
      // Matches OriginalEntity's radius54/height58 defaults: type id 1's
      // static descriptor (DAT_00318b68), the lead player's own type.
      const float bodyHeight = 0.8f;
      const float bodyHalfWidth = 0.15f;
      const float minX = foot.x - bodyHalfWidth;
      const float maxX = foot.x + bodyHalfWidth;
      const float minY = foot.y;
      const float maxY = foot.y + bodyHeight;
      const float minZ = foot.z - bodyHalfWidth;
      const float maxZ = foot.z + bodyHalfWidth;
      glColor3f(1.0f, 0.15f, 0.82f);
      glBegin(GL_LINES);
      glVertex3f(minX, minY, minZ);
      glVertex3f(maxX, minY, minZ);
      glVertex3f(maxX, minY, minZ);
      glVertex3f(maxX, minY, maxZ);
      glVertex3f(maxX, minY, maxZ);
      glVertex3f(minX, minY, maxZ);
      glVertex3f(minX, minY, maxZ);
      glVertex3f(minX, minY, minZ);
      glVertex3f(minX, maxY, minZ);
      glVertex3f(maxX, maxY, minZ);
      glVertex3f(maxX, maxY, minZ);
      glVertex3f(maxX, maxY, maxZ);
      glVertex3f(maxX, maxY, maxZ);
      glVertex3f(minX, maxY, maxZ);
      glVertex3f(minX, maxY, maxZ);
      glVertex3f(minX, maxY, minZ);
      glVertex3f(minX, minY, minZ);
      glVertex3f(minX, maxY, minZ);
      glVertex3f(maxX, minY, minZ);
      glVertex3f(maxX, maxY, minZ);
      glVertex3f(maxX, minY, maxZ);
      glVertex3f(maxX, maxY, maxZ);
      glVertex3f(minX, minY, maxZ);
      glVertex3f(minX, maxY, maxZ);

      const float facingLength = bodyHalfWidth * 2.4f;
      glVertex3f(foot.x, foot.y + bodyHeight * 0.45f, foot.z);
      glVertex3f(foot.x + std::cos(player.facingRadians) * facingLength,
                 foot.y + bodyHeight * 0.45f,
                 foot.z - std::sin(player.facingRadians) * facingLength);
      glEnd();

      glLineWidth(1.0f);
    }

    // The climbable faces FUN_00257610 linked into DAT_00355020: walls green,
    // climb-over lips orange, the face the lead holds yellow. A line joins
    // each face's centre to every neighbour it can move to -- a gap in the
    // lines is a gap the stick cannot cross.
    void drawClimbFaces(const orphen::ported::psm2::Psm2RuntimeState &map,
                        const orphen::ported::entity::ClimbGraph &graph,
                        std::int16_t heldFace)
    {
      const auto &positions = map.DAT_0035569c_sectionCRecords;
      const std::size_t count = std::min(map.DAT_003556b0_dRecords78.size(), map.DAT_003556ac_dRecords80.size());
      const auto valid = [&](std::int16_t primitive)
      { return primitive >= 0 && static_cast<std::size_t>(primitive) < count; };
      // A little off the face along its normal, so the lines are not buried in it.
      const auto lifted = [&](std::int16_t primitive)
      {
        const auto &record80 = map.DAT_003556ac_dRecords80[static_cast<std::size_t>(primitive)];
        return toViewerSpace({record80.center.x + record80.normal.x * 0.05f,
                              record80.center.y + record80.normal.y * 0.05f,
                              record80.center.z + record80.normal.z * 0.05f});
      };

      glPushAttrib(GL_ENABLE_BIT | GL_DEPTH_BUFFER_BIT | GL_COLOR_BUFFER_BIT | GL_POLYGON_BIT | GL_LINE_BIT |
                   GL_CURRENT_BIT);
      glDisable(GL_TEXTURE_2D);
      glBindTexture(GL_TEXTURE_2D, 0);
      glDisable(GL_CULL_FACE);
      glEnable(GL_DEPTH_TEST);
      glDepthMask(GL_FALSE);
      glEnable(GL_BLEND);
      glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
      glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
      glEnable(GL_POLYGON_OFFSET_FILL);
      glPolygonOffset(-2.0f, -2.0f);

      const auto faceColour = [&](std::int16_t primitive, float alpha)
      {
        if (primitive == heldFace)
        {
          glColor4f(1.0f, 0.95f, 0.15f, alpha + 0.25f);
        }
        else if (orphen::ported::entity::isClimbLipTerrain(
                     map.DAT_003556b0_dRecords78[static_cast<std::size_t>(primitive)].terrainFlags))
        {
          glColor4f(1.0f, 0.55f, 0.1f, alpha);
        }
        else
        {
          glColor4f(0.2f, 0.95f, 0.35f, alpha);
        }
      };
      const auto corners = [&](std::int16_t primitive, auto &&emit)
      {
        const auto &indices = map.DAT_003556b0_dRecords78[static_cast<std::size_t>(primitive)].vertexIndices;
        const std::size_t cornerCount = indices[2] == indices[3] ? 3 : 4;
        for (std::size_t corner = 0; corner < cornerCount; ++corner)
        {
          if (indices[corner] < positions.size())
          {
            const auto vertex = toViewerSpace(positions[indices[corner]].position);
            emit(vertex);
          }
        }
      };

      for (const auto &record : graph)
      {
        if (!valid(record.primitive))
        {
          continue;
        }
        faceColour(record.primitive, 0.28f);
        glBegin(GL_POLYGON);
        corners(record.primitive, [](const auto &v) { glVertex3f(v.x, v.y, v.z); });
        glEnd();
      }

      glLineWidth(1.5f);
      for (const auto &record : graph)
      {
        if (!valid(record.primitive))
        {
          continue;
        }
        faceColour(record.primitive, 0.7f);
        glBegin(GL_LINE_LOOP);
        corners(record.primitive, [](const auto &v) { glVertex3f(v.x, v.y, v.z); });
        glEnd();
      }

      glLineWidth(2.0f);
      glColor4f(0.3f, 0.85f, 1.0f, 0.9f);
      glBegin(GL_LINES);
      for (const auto &record : graph)
      {
        if (!valid(record.primitive))
        {
          continue;
        }
        for (const std::int16_t neighbour : record.neighbours)
        {
          if (valid(neighbour))
          {
            const auto from = lifted(record.primitive);
            const auto to = lifted(neighbour);
            glVertex3f(from.x, from.y, from.z);
            glVertex3f(to.x, to.y, to.z);
          }
        }
      }
      glEnd();

      glPopAttrib();
    }

    // Draws a short label at a world position, facing the camera. The basis
    // comes out of the current modelview matrix rather than being passed in, so
    // this works from either camera path without either of them knowing.
    std::string hexLabel(std::int32_t value)
    {
      static const char *digits = "0123456789ABCDEF";
      const std::uint32_t unsignedValue = static_cast<std::uint32_t>(value);
      std::string text;
      bool started = false;
      for (int shift = 28; shift >= 0; shift -= 4)
      {
        const std::uint32_t nibble = (unsignedValue >> shift) & 0xF;
        if (nibble != 0 || started || shift == 0)
        {
          text.push_back(digits[nibble]);
          started = true;
        }
      }
      return text;
    }

    void drawBillboardLabel(const std::string &text,
                            const orphen::ported::psm2::Vec3 &viewerAnchor,
                            float glyphHeight)
    {
      // Rows 0 and 1 of the modelview are the world directions that map to
      // view-space +x and +y. Which way those point on screen depends on the
      // projection, and the two camera paths disagree: the free viewer's
      // glFrustum is y-up, while the ported camera's view space is y-down and
      // its projection negates y to compensate (see glCameraFor). Taking the
      // sign from the projection's diagonal keeps this correct for both
      // instead of baking in one convention.
      float modelview[16] = {};
      float projection[16] = {};
      glGetFloatv(GL_MODELVIEW_MATRIX, modelview);
      glGetFloatv(GL_PROJECTION_MATRIX, projection);

      const float horizontalSign = projection[0] < 0.0f ? -1.0f : 1.0f;
      const float verticalSign = projection[5] < 0.0f ? -1.0f : 1.0f;

      const orphen::ported::psm2::Vec3 right{modelview[0] * horizontalSign,
                                             modelview[4] * horizontalSign,
                                             modelview[8] * horizontalSign};
      const orphen::ported::psm2::Vec3 up{modelview[1] * verticalSign,
                                          modelview[5] * verticalSign,
                                          modelview[9] * verticalSign};

      const float glyphWidth = glyphHeight * 0.62f;
      const float advance = glyphWidth * 1.25f;
      const float totalWidth = advance * static_cast<float>(text.size());
      float penOffset = -totalWidth * 0.5f;

      glBegin(GL_LINES);
      for (char character : text)
      {
        const char upperCase = static_cast<char>(std::toupper(static_cast<unsigned char>(character)));
        int segmentCount = 0;
        const StrokeSegment *segments = glyphStrokeSegments(upperCase, segmentCount);
        for (int index = 0; index < segmentCount; ++index)
        {
          const StrokeSegment &segment = segments[index];
          const float x0 = penOffset + segment.x0 * glyphWidth;
          const float x1 = penOffset + segment.x1 * glyphWidth;
          const float y0 = segment.y0 * glyphHeight;
          const float y1 = segment.y1 * glyphHeight;
          glVertex3f(viewerAnchor.x + right.x * x0 + up.x * y0,
                     viewerAnchor.y + right.y * x0 + up.y * y0,
                     viewerAnchor.z + right.z * x0 + up.z * y0);
          glVertex3f(viewerAnchor.x + right.x * x1 + up.x * y1,
                     viewerAnchor.y + right.y * x1 + up.y * y1,
                     viewerAnchor.z + right.z * x1 + up.z * y1);
        }
        penOffset += advance;
      }
      glEnd();
    }

    void emitBoxEdges(float minX, float minY, float minZ, float maxX, float maxY, float maxZ)
    {
      glVertex3f(minX, minY, minZ); glVertex3f(maxX, minY, minZ);
      glVertex3f(maxX, minY, minZ); glVertex3f(maxX, minY, maxZ);
      glVertex3f(maxX, minY, maxZ); glVertex3f(minX, minY, maxZ);
      glVertex3f(minX, minY, maxZ); glVertex3f(minX, minY, minZ);
      glVertex3f(minX, maxY, minZ); glVertex3f(maxX, maxY, minZ);
      glVertex3f(maxX, maxY, minZ); glVertex3f(maxX, maxY, maxZ);
      glVertex3f(maxX, maxY, maxZ); glVertex3f(minX, maxY, maxZ);
      glVertex3f(minX, maxY, maxZ); glVertex3f(minX, maxY, minZ);
      glVertex3f(minX, minY, minZ); glVertex3f(minX, maxY, minZ);
      glVertex3f(maxX, minY, minZ); glVertex3f(maxX, maxY, minZ);
      glVertex3f(maxX, minY, maxZ); glVertex3f(maxX, maxY, maxZ);
      glVertex3f(minX, minY, maxZ); glVertex3f(minX, maxY, maxZ);
    }

    // Script-spawned entities, drawn as pink boxes at the collision size their
    // type descriptor gives. An entity whose descriptor could not be resolved --
    // ids from 0x272 up ship with the map, not the executable -- is drawn in a
    // duller shade at a default size and labelled so, rather than pretending to
    // a size nobody knows.
    // The entity's root world matrix, standing in for FUN_0020cdc0 (which has
    // not been analysed). Built from the fields the debug box already proves
    // correct: position +0x20/+0x24/+0x28, facing +0x5C about the world's
    // vertical axis, and scale +0x14C.
    orphen::ported::model::Matrix4 entityRootMatrix(const orphen::port::SceneObjectView &object)
    {
      return orphen::ported::model::FUN_0020cdc0_entity_root(
          {object.position.x, object.position.y, object.position.z}, object.facingRadians,
          object.rotationX154, object.rotationY158, object.scale, object.scaleZ150);
    }

    // Draws one model's primitives. Vertices are transformed on the CPU by their
    // own bone's matrix -- one rigid bone per vertex, which is what the vertex
    // bone table at PSC3 header +0x18 selects and what FUN_0020eec0's palette
    // upload implies -- then emitted in viewer space, so the camera fold in
    // glCameraFor keeps working unchanged.
    //
    // This is the rasterising half of FUN_00212058 / FUN_002129b8. The GIF
    // command buffer those build is not reproduced; the primitive walk, the
    // triangle-vs-quad test, the per-corner UVs and the colour lookup are.
    void drawObjectModel(const orphen::port::SceneObjectView &object,
                         const std::vector<unsigned int> &slotTextures)
    {
      if (!object.submitted())
      {
        return;
      }
      const auto &model = *object.model;
      if (model.submeshes.empty() || model.primitives.empty())
      {
        return;
      }

      // Built during the simulation step, in PortRuntime::attachModel, because
      // FUN_0020d188's filter is stateful across frames. Anything published
      // without one is a model the pose walk could not reach.
      const std::vector<orphen::ported::model::Matrix4> &palette = object.bonePalette;
      if (palette.empty())
      {
        return;
      }

      // FUN_0020eec0:67-94, once per model rather than per vertex: the entity's
      // own position resolves table slots 0..2 into VU1's directional lights
      // 1..3, and everything past them is summed flat into the additive tint at
      // ctx+0x1BC. The original reads that position from the per-draw context at
      // +0xA0; the port uses the entity root, which is what the context is built
      // from. Nothing in the two dumps pins +0xA0 down independently, so that is
      // the one assumption in this path.
      orphen::ported::render::SceneLighting::DynamicContribution entityLights;
      const orphen::ported::render::SceneLighting::DynamicContribution *entityLightsPointer =
          nullptr;
      if (g_sceneLighting != nullptr && g_sceneLighting->pointLightCount != 0)
      {
        g_sceneLighting->buildEntityContribution(
            {object.position.x, object.position.y, object.position.z}, entityLights);
        entityLightsPointer = &entityLights;
      }

      // FUN_0020eec0:53-61. The entity's +0x138 is added onto that same byte
      // triple, one channel at a time, clamped at 255 -- it is not a separate
      // pass and not a modulator. **This is the hit flash**, and it had no
      // reader at all: six places in the port write +0x138 (both bosses, the
      // swarm crab, the fade ramp, object register 0x23) and the draw never
      // looked at it, so nothing in the game has ever flashed.
      //
      // The add runs whether or not the scene has dynamic point lights, so it
      // has to be able to raise the pointer on its own. The original always
      // writes ctx+0x1BC from VU0 first and then tests +0x138 separately.
      if (object.fadeColor138 != 0)
      {
        for (int channel = 0; channel < 3; ++channel)
        {
          const float byte =
              static_cast<float>((object.fadeColor138 >> (channel * 8)) & 0xFFu);
          entityLights.additive[channel] =
              std::min(255.0f, entityLights.additive[channel] + byte);
        }
        entityLightsPointer = &entityLights;
      }

      // FUN_0020c810:140. A zero +0x134 is "not fading" and becomes 0x80.
      // FUN_0020eec0:115 then uploads anything from 0x7F up as 0, which is
      // VU1's own "not fading": no ceiling and no forced ABE.
      g_entityFadeAlpha = object.fadeLevel == 0 || object.fadeLevel >= 0x7F
                              ? 1.0f
                              : static_cast<float>(object.fadeLevel) / 128.0f;

      g_currentDrawProbe = nullptr;
      if (g_entityDrawProbes != nullptr)
      {
        auto &probe = g_entityDrawProbes->emplace_back();
        probe.slot = object.slot;
        probe.typeId = object.typeId;
        probe.fadeAlpha = g_entityFadeAlpha;
        g_currentDrawProbe = &probe;
      }

      // **Backface culling is per primitive.** FUN_00212058:218 writes the
      // primitive's flag bit 0 into draw header byte 9, and the shared VU1
      // path culls by screen winding at 0x16f..0x18e unless that byte is set
      // (docs/vu1_microprogram.md) -- the same test, and the same bit, the map
      // path already applies. The party models lean on it: grp_0001 flags 294
      // of its 940 primitives two-sided. A GS dump of s14_e001 bears it out:
      // the battle logo (grp_0183, no two-sided primitives) reaches the GS
      // 583:1 in one winding, and the party textures 3:1 to 10:1, where an
      // unculled closed mesh would be near even.
      //
      // This path used to draw everything double-sided, because culling every
      // primitive -- two-sided ones included -- punched holes in the party
      // models. Unculled, a model drawn without a depth test (bucket 0x1005,
      // the battle logo) shows its far walls through its front.
      //
      // Only when the world pass is culling, as the map path does, so the free
      // viewer still shows both sides.
      const GLboolean cullWasEnabled = glIsEnabled(GL_CULL_FACE);
      const bool cullingAllowed = cullWasEnabled == GL_TRUE;
      constexpr std::uint16_t kPrimitiveTwoSided = 0x0001;
      bool cullActive = false;
      glDisable(GL_CULL_FACE);
      if (cullingAllowed)
      {
        glCullFace(GL_BACK);
        glFrontFace(GL_CCW);
      }

      // **Discard fully transparent texels before the depth write.** Blending
      // alone makes them invisible but they still occlude: a cutout texel wrote
      // depth, so anything drawn behind it afterwards was rejected. That is why
      // grp_0003's hair, which drapes over the thigh and has transparent
      // regions, took the jeans behind it out along with itself.
      //
      // The GS does this with its own alpha test rather than by not writing
      // depth, but the visible result is the same and GL_ALPHA_TEST is the
      // fixed-function equivalent. Only exactly-zero alpha is discarded, so
      // nothing that was visible before can disappear.
      glEnable(GL_ALPHA_TEST);
      glAlphaFunc(GL_GREATER, 0.0f);

      const unsigned int texture =
          (object.textureSlot >= 0 &&
           static_cast<std::size_t>(object.textureSlot) < slotTextures.size())
              ? slotTextures[static_cast<std::size_t>(object.textureSlot)]
              : 0u;
      if (g_currentDrawProbe != nullptr)
      {
        g_currentDrawProbe->boundSlot = object.textureSlot;
        g_currentDrawProbe->boundTextureUploaded = texture != 0;
      }
      if (texture != 0)
      {
        glEnable(GL_TEXTURE_2D);
        glBindTexture(GL_TEXTURE_2D, texture);
      }
      else
      {
        glDisable(GL_TEXTURE_2D);
      }

      // Shared with the click probe, deliberately: a probe that computed vertex
      // positions its own way could agree with itself and still not describe
      // what was drawn.
      const auto posed = [&](std::uint16_t vertexIndex) {
        return orphen::harness::posedViewerVertex(model, palette, vertexIndex);
      };

      // The blend state a subdraw's mode nibble selects, from the GS register
      // blocks at VU1 memory 608 + mode*3 (see SceneLighting). State changes are
      // illegal between glBegin/glEnd, so switching mode closes the current
      // batch and opens a new one; passes are emitted in the original's order,
      // so a run of same-mode passes still costs one batch.
      // Blend and depth state are restored on the way out rather than reset to
      // assumed values: the map path draws after this one and has its own
      // blending, and hardcoding a "default" here turned its alpha-blended
      // geometry -- the hanging chains -- opaque.
      glPushAttrib(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

      if (g_renderStats != nullptr)
      {
        ++g_renderStats->entityModels;
      }

      batchReset(texture != 0);

      // Texturing is per *pass*, not per model: a model with a bound texture can
      // still carry bit-15 passes that draw flat colour, and a pass can name a
      // different sheet entirely (see passTextureFor below). Switching it closes
      // the batch, the same way a blend-mode change does.
      unsigned int activeTexture = texture;
      const auto setTexture = [&activeTexture](unsigned int id) {
        if (activeTexture == id)
        {
          return;
        }
        batchFlush();
        activeTexture = id;
        if (id != 0)
        {
          glEnable(GL_TEXTURE_2D);
          glBindTexture(GL_TEXTURE_2D, id);
        }
        else
        {
          glDisable(GL_TEXTURE_2D);
        }
        g_batchTextured = id != 0;
        applyGsTextureEnv(g_batchTextured);
      };

      int activeBlendMode = -1;
      int activeBlendEnabled = -1;
      // Two independent things. `mode` picks a GS register block -- ALPHA_1 and
      // ZBUF.ZMSK -- while `blend` is PRIM's ABE bit, which FUN_00212058:140
      // raises for any pass whose texFlags name a mode and never lowers again.
      // So block 0 is not "the opaque one": a pass folded back to it at full
      // alpha still blends, against 0x44, with depth writes left on.
      const auto setBlendState = [&activeBlendMode, &activeBlendEnabled](int mode, bool blend) {
        if (mode == activeBlendMode && static_cast<int>(blend) == activeBlendEnabled)
        {
          return;
        }
        if (g_renderStats != nullptr)
        {
          ++g_renderStats->entityBatches;
        }
        // Where glEnd used to be: everything accumulated under the old blend
        // state goes out before the new state is set, so the order the GS would
        // have seen is preserved.
        batchFlush();
        activeBlendMode = mode;
        activeBlendEnabled = static_cast<int>(blend);
        if (blend)
        {
          glEnable(GL_BLEND);
        }
        else
        {
          glDisable(GL_BLEND);
        }
        switch (mode)
        {
        case 2:
          // ALPHA 0x48, (Cs - 0) * As + Cd. ZMSK is set on this block, so it
          // tests depth without writing, and LEQUAL because an overlay pass sits
          // at exactly the depth the base pass just wrote.
          glBlendFunc(GL_SRC_ALPHA, GL_ONE);
          glDepthMask(GL_FALSE);
          glDepthFunc(GL_LEQUAL);
          break;
        case 1:
        case 3:
          // Mode 1 is ALPHA 0x44 with ZMSK set. Mode 3 is ALPHA 0xa1,
          // (Cd - Cs) * 128 >> 7, a reverse subtract that needs
          // glBlendEquation -- not in the fixed-function entry points this
          // harness links, and unused by every model in s01_e024. It falls back
          // to straight alpha so it shows up as wrong rather than as missing.
          glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
          glDepthMask(GL_FALSE);
          glDepthFunc(GL_LEQUAL);
          break;
        case 0:
        default:
          // Block 0 is ALPHA 0x44 as well, and the only block with ZMSK clear.
          // Its ZTST is GEQUAL like every other block's, and it has to be: a
          // full-alpha layer folds to this mode and lies on the pass before it.
          glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
          glDepthMask(GL_TRUE);
          glDepthFunc(GL_LEQUAL);
          break;
        }
      };

      // GL's current texture coordinate, carried by hand. Scoped to the model
      // the same way the GL state it replaces effectively was.
      float currentU = 0.0f;
      float currentV = 0.0f;
      // Whether the pass being emitted takes fogCeilingAlpha.
      bool passTakesFogCeiling = false;

      for (const auto &primitive : model.primitives)
      {
        if (primitive.skipped())
        {
          continue;
        }
        const std::size_t corners = primitive.cornerCount();
        bool inRange = true;
        for (std::size_t corner = 0; corner < corners; ++corner)
        {
          inRange = inRange && primitive.vertexIndices[corner] < model.vertices.size();
        }
        if (!inRange)
        {
          continue;
        }

        // Entity +0x168's hidden bones. One corner is enough: on VU1 that
        // corner has no finite screen position, so the whole primitive is gone.
        if (object.touchesHiddenBone(model, primitive))
        {
          continue;
        }

        // Header byte 9. Cull state cannot change inside a batch.
        const bool wantCull = cullingAllowed && (primitive.flags & kPrimitiveTwoSided) == 0;
        if (wantCull != cullActive)
        {
          batchFlush();
          if (wantCull)
          {
            glEnable(GL_CULL_FACE);
          }
          else
          {
            glDisable(GL_CULL_FACE);
          }
          cullActive = wantCull;
        }

        // FUN_00212058 draws one pass per active subdraw index, in order, each
        // with the blend mode its texFlags select. Pass 0 is the opaque base and
        // the later ones are overlays -- additive glow layers, mostly. Drawing
        // only the base is what the port did before it had per-pass blend state,
        // and it is what made map_009f's chest look flat next to the real frame.
        std::array<orphen::ported::psm2::Vec3, 4> points{};
        for (std::size_t corner = 0; corner < corners; ++corner)
        {
          points[corner] = posed(primitive.vertexIndices[corner]);
        }
        if (g_renderStats != nullptr)
        {
          ++g_renderStats->entityPrimitives;
          g_renderStats->vertexTransforms += corners;
        }

        const auto emit = [&](std::size_t corner,
                              const orphen::ported::model::Psc3Subdraw *subdraw,
                              float passAlpha,
                              int colourOverride) {
          // Immediate mode carried the last glTexCoord2f forward when a pass
          // did not set one; the array path has to say so explicitly, so the
          // pair persists across emits exactly as GL's current-texcoord did.
          if (subdraw != nullptr)
          {
            const std::uint16_t packed = subdraw->packedUv[corner];
            // (V << 8) | U -- low byte is U, high byte is V, 8-bit texel
            // coordinates over a 256x256 page, no V flip.
            //
            // The decompiled code cannot settle the byte order: FUN_002129b8
            // copies the halfword into the VIF packet verbatim and the split
            // happens in the VU1 microprogram, which is not in the
            // decompilation. This order is the one
            // tools/resource_extract/v2/psc3_gltf.py uses, which was arrived at
            // by looking at textured exports rather than by reading code.
            currentU = static_cast<float>(packed & 0xFF) / 256.0f;
            currentV = static_cast<float>((packed >> 8) & 0xFF) / 256.0f;
            // FUN_00212058:183 puts the pass's texture bank -- texFlags bits
            // 13..11 -- into the draw header, and VU1 adds the (u, v) at that
            // index of the 0x2B0 block FUN_0020EEC0 uploaded. Bank 0 is "does
            // not animate"; banks 1..7 are the script's tracks 0..6.
            //
            // This is the ring under a battle character. grp_00a8 puts its
            // ground layer on bank 3 and its wall on bank 1, and those two
            // tracks scroll U at 1 and 4 texels a frame -- the shimmer, and the
            // only thing about the ring that moves.
            const std::uint16_t bank = subdraw->textureBank();
            if (bank != 0 && bank <= object.uvAnimationOffsets.size())
            {
              currentU += object.uvAnimationOffsets[bank - 1].u;
              currentV += object.uvAnimationOffsets[bank - 1].v;
            }

            // Selector 0xF is the 0x3E pass (FUN_00212058:200-204), and VU1
            // 0x00E7 throws the baked coordinate away. The normal is the one
            // FUN_00212058:287-299 packs -- `trunc(n * 126)`, per vertex under
            // flag 0x8 and the primitive's otherwise -- turned by the bone the
            // way 0x00F0..0x00F2 turn it (an orthonormal palette, so its length
            // survives), and header byte 7 is that same flag 0x8.
            if (subdraw->textureSlot() == 0xF)
            {
              const bool perVertexNormal = primitive.perVertexColour();
              const std::uint16_t normalIndex =
                  perVertexNormal ? model.vertices[primitive.vertexIndices[corner]].normalIndex
                                  : primitive.flatNormalIndex;
              orphen::ported::psm2::Vec3 packed{};
              if (normalIndex < model.normals.size())
              {
                const auto &n = model.normals[normalIndex];
                packed = {std::trunc(n.x * 126.0f), std::trunc(n.y * 126.0f), std::trunc(n.z * 126.0f)};
              }
              const float length =
                  std::sqrt(packed.x * packed.x + packed.y * packed.y + packed.z * packed.z);
              orphen::ported::psm2::Vec3 turned{};
              if (length > 0.0f)
              {
                const auto unit = orphen::harness::posedWorldNormal(
                    model, palette, model.vertices[primitive.vertexIndices[corner]].boneIndex,
                    {packed.x / length, packed.y / length, packed.z / length});
                turned = {unit.x * length, unit.y * length, unit.z * length};
              }
              // points[] are in viewer space, (x, z, -y) of the game's.
              const auto &viewer = points[corner];
              const orphen::ported::psm2::Vec3 gamePosition{viewer.x, -viewer.z, viewer.y};
              const auto st = placeShineCoordinate(
                  vu1_00e7_shineCoordinate(turned, gamePosition, perVertexNormal));
              currentU = st.first;
              currentV = st.second;
            }
          }
          // Flat-shaded primitives hold one colour at colourIndex; only the
          // per-vertex ones have a colour per corner. Same for the normal:
          // +0x06 per vertex under flag 0x8, +0x16 for the whole primitive
          // otherwise.
          // FUN_002129b8 line 87: a bit-15 pass replaces the primitive's own
          // +0x0A with the low 15 bits of the pass index. Everything else about
          // the lookup -- per-corner under flag 0x8, corner 0's colour reused
          // otherwise -- is the same either way.
          const bool untexturedPass = colourOverride >= 0;
          const std::size_t colourBase =
              untexturedPass ? static_cast<std::size_t>(colourOverride)
                             : primitive.colourIndex;
          const std::size_t colourEntry =
              primitive.perVertexColour() ? colourBase + corner : colourBase;

          float light[3] = {1.0f, 1.0f, 1.0f};
          // Draw header byte 15, FUN_00212058:229: primitive flag bit 8 makes
          // VU1 0x01ba branch past the whole lighting block, so vf17 keeps the
          // raw LQI'd vertex colour and the authored value reaches the GS
          // untouched.
          //
          // grp_0172 is the case that shows why this matters. The chest lid is
          // 72 primitives -- the only bit-8 set in the model -- and all 72 share
          // colourIndex 21, whose four corners are (0,0,0), (0,0,0),
          // (128,128,128), (128,128,128): a ramp to full brightness, not a flat
          // colour. Lit, the bright corners get multiplied by the modulator
          // (about 0.54, 0.77, 1.10 for an up-facing normal) and come out dimmer
          // and bluer; unlit they stay at 1.0 and keep the texture's warm red.
          // That is exactly the difference between the port and the real frame.
          const bool unlit =
              g_sceneLighting != nullptr && g_sceneLighting->applyUnlitFlag &&
              (primitive.flags & orphen::ported::model::kPrimitiveUnlit) != 0;
          if (g_sceneLighting != nullptr && g_sceneLighting->active && !unlit)
          {
            const std::uint16_t normalIndex =
                primitive.perVertexColour()
                    ? model.vertices[primitive.vertexIndices[corner]].normalIndex
                    : primitive.flatNormalIndex;
            if (normalIndex < model.normals.size())
            {
              const std::uint16_t bone =
                  model.vertices[primitive.vertexIndices[corner]].boneIndex;
              if (g_renderStats != nullptr)
              {
                ++g_renderStats->lightingEvaluations;
              }
              // Header byte 14, FUN_00212058:228: the complement of the
              // primitive's +0x0D, which VU1 scales by 1/320 into vf15.z.
              g_sceneLighting->modulator(
                  orphen::harness::posedWorldNormal(model, palette, bone,
                                                    model.normals[normalIndex]),
                  g_sceneLighting->applyEntityLightFloor
                      ? orphen::ported::render::SceneLighting::floorFromSourceByte(
                            primitive.alphaByte)
                      : 0.0f,
                  light, entityLightsPointer);
            }
          }

          float colour[4] = {0.0f, 0.0f, 0.0f, passAlpha};
          if (colourEntry * 3 + 2 < model.colours.size())
          {
            // **Two different conventions, and which applies depends on TME.**
            // A textured pass modulates: the GS computes (Ct * Cv) >> 7, so a
            // vertex colour of 0x80 means "x1.0" and the divisor is 128, the
            // same one the map path uses. An untextured pass has no texture to
            // modulate -- FUN_00212058's mode 2 never sets TME -- so the colour
            // register goes straight to the framebuffer over 0..255.
            //
            // grp_001E is the case that shows it. Its one colour entry is
            // (191, 0, 0): meaningless as a modulator (x1.49, clamped to a
            // blown-out pure red) and exactly right as a colour, 0xBF.
            //
            // The textured divisor is 256, not 128, because applyGsTextureEnv
            // multiplies by two afterwards -- see there. The untextured one
            // stays 255 and stays clamped: that pass has no texture unit in
            // front of it, so its colour really is capped at full scale.
            const float scale = untexturedPass ? 1.0f / 255.0f : 1.0f / 256.0f;
            const float ceiling = untexturedPass ? 1.0f : 255.0f / 256.0f;
            colour[0] = std::min(ceiling, model.colours[colourEntry * 3 + 0] * scale * light[0]);
            colour[1] = std::min(ceiling, model.colours[colourEntry * 3 + 1] * scale * light[1]);
            colour[2] = std::min(ceiling, model.colours[colourEntry * 3 + 2] * scale * light[2]);
          }
          else
          {
            // No colour entry is an implicit 0x80, i.e. x1.0 -- which the
            // combiner needs as 0.5 so the doubling lands back on x1.0.
            const float implicit = untexturedPass ? 1.0f : 0.5f;
            const float ceiling = untexturedPass ? 1.0f : 255.0f / 256.0f;
            colour[0] = std::min(ceiling, light[0] * implicit);
            colour[1] = std::min(ceiling, light[1] * implicit);
            colour[2] = std::min(ceiling, light[2] * implicit);
          }
          const float fogAmount = fogAmountAt(points[corner].x, points[corner].y, points[corner].z);
          if (passTakesFogCeiling)
          {
            colour[3] = fogCeilingAlpha(colour[3], fogAmount);
          }
          // FGE only gates the GS's blend toward the fog colour. The ceiling
          // above is VU1's and does not look at it.
          const bool fogged = (primitive.flags & orphen::ported::model::kPrimitiveNoFog) == 0;
          batchPush(points[corner], currentU, currentV, colour, fogged ? fogAmount : 0.0f);
        };

        for (std::size_t pass = 0; pass < 4; ++pass)
        {
          const std::int16_t index = primitive.subdrawIndices[pass];
          // **Only -1 skips a pass.** FUN_00212058 line 106 tests for exactly
          // that value; any other negative is a pass that draws *untextured*,
          // with the low 15 bits standing in for the primitive's colour index
          // (FUN_002129b8 lines 85-111). Treating every negative as "no pass"
          // dropped 26 passes on grp_0001, 43 on grp_0009 -- and all 20 of
          // grp_001E, which is why the bandana was invisible.
          if (index == -1)
          {
            continue;
          }
          const bool untexturedPass = index < 0;
          const int colourOverride = untexturedPass ? (index & 0x7FFF) : -1;
          const orphen::ported::model::Psc3Subdraw *subdraw =
              !untexturedPass && static_cast<std::size_t>(index) < model.subdraws.size()
                  ? &model.subdraws[static_cast<std::size_t>(index)]
                  : nullptr;

          // FUN_00212058:137-141. A pass whose texFlags carry a mode raises
          // ABE (`plVar5[1] |= 0x40`) and keeps it; 0x7F is the sentinel for
          // 0x80, fully opaque, and anything else is the value straight out of
          // the low seven bits.
          int mode = 0;
          bool blend = false;
          float passAlpha = g_entityFadeAlpha;
          if (subdraw != nullptr)
          {
            mode = static_cast<int>(subdraw->blendMode());
            if (mode != 0)
            {
              blend = true;
              const std::uint16_t raw = subdraw->alpha();
              passAlpha = raw == 0x7F ? 1.0f : static_cast<float>(raw) / 128.0f;
              // Full alpha sends mode 1 back to register block 0 -- and only
              // mode 1, not the additive one, where full alpha still means
              // something. That fold does *not* switch the pass off: the
              // original rewrites the block index at plVar5[6] and leaves ABE
              // standing, so the pass keeps blending, now with depth writes on.
              // It still comes out solid wherever the sheet is opaque, because
              // under MODULATE the GS's As is texel alpha times vertex alpha and
              // the vertex alpha here is 0x80 -- which is why grp_0172's 60
              // passes look right either way. Where the sheet has a graded
              // alpha channel it feathers, and treating the fold as opaque is
              // what made Sephy's bangs a set of solid strips over her face:
              // 84 draws in the s01_e012 dump, every one of them ABE 1,
              // ALPHA 0x44, ZMSK 0.
              if (raw == 0x7F && mode == 1)
              {
                mode = 0;
              }
              passAlpha = std::min(passAlpha, g_entityFadeAlpha);
            }
          }
          // A fading entity blends whatever its passes say, **untextured ones
          // included**. FUN_00212058 builds every pass a second GIF tag with
          // ABE set (param_3[10]), and VU1 0x01EC..0x01F0 swaps it in whenever
          // the fade byte at 0x278.z is non-zero. Leaving the untextured passes
          // out of this left hard solid specks at the party's feet in s03_e006
          // while the rest of each model was nearly transparent.
          //
          // **It stays on register block 0.** The fade never touches the block
          // index -- only a pass's own texFlags mode rewrites it -- and block 0
          // is the one block with ZMSK clear, so a faded model still writes
          // depth. Promoting to mode 1 here turned the depth mask off and let
          // every triangle draw over every other in submission order: at the
          // game over's 0x7C the colour is within 3% of opaque but the body
          // came out see-through, the far arm showing through the torso.
          // Confirmed on hardware by poking the lead's +0x134 down to 0x08
          // mid-game-over: the body blends with the floor behind it -- so ABE
          // really does come on -- and its own limbs stay correctly sorted.
          if (g_entityFadeAlpha < 1.0f)
          {
            blend = true;
          }
          // FUN_002129B8:87-110 and FUN_00212058:153-167. An untextured pass is
          // only opaque when the primitive's +0x08 lacks bit 0x200. With it,
          // the colour entry *after* the pass's own -- or after the primitive's
          // per-corner run under flag 0x8 -- is not a colour: its first byte is
          // the vertex alpha (0xFF meaning 0x80, anything else halved) and its
          // second, shifted up by 11, picks a register block -- 0x4000 block 1,
          // 0x2000 block 2, 0x1000 block 3 -- and raises ABE.
          //
          // The Equip screen's ring (type 0x4C, no subdraws at all) is the case
          // that shows it: a GS dump has every one of its 55 draws untextured,
          // ABE on, ALPHA 0x48 and vertex colour (0, 128, 255, 63) -- additive
          // at half strength, (0, 61, 124) on screen and double that where the
          // band crosses itself.
          if (untexturedPass && (primitive.flags & 0x200u) != 0)
          {
            const std::size_t at =
                primitive.perVertexColour()
                    ? (static_cast<std::size_t>(colourOverride) + corners) * 3
                    : static_cast<std::size_t>(colourOverride) * 3 + 3;
            if (at + 1 < model.colours.size())
            {
              const std::uint32_t alphaByte = model.colours[at];
              const std::uint32_t word = alphaByte | (static_cast<std::uint32_t>(model.colours[at + 1]) << 11);
              passAlpha = std::min(
                  static_cast<float>(alphaByte == 0xFF ? 0x80u : alphaByte >> 1) / 128.0f,
                  g_entityFadeAlpha);
              if ((word & 0x7000u) != 0)
              {
                mode = (word & 0x4000u) != 0 ? 1 : (word & 0x2000u) != 0 ? 2 : 3;
                blend = true;
              }
            }
          }
          setBlendState(mode, blend);
          passTakesFogCeiling = mode != 0 || g_entityFadeAlpha < 1.0f;

          // **A pass picks its own sheet.** FUN_00212058:180-208 reads the
          // subdraw's texFlags bits 10..7 and writes packet byte 6 from it:
          //
          //   selector 0     -> 0x3F, the entity's own bound slot
          //   selector 0xF   -> 0x3E with byte 5 = 0x11, the special mode the
          //                     map path reaches through its own type 9
          //   selector 1..0xE, primitive flag 0x800 clear
          //                  -> byte 6 = the selector itself, and on the map
          //                     path (FUN_00211230:186) byte 6 is
          //                     `globalTextureSlot + 1` -- so this names global
          //                     slot `selector - 1`, not the bound one
          //   selector 1..0xE, primitive flag 0x800 set
          //                  -> byte 6 goes back to 0x3F and the selector rides
          //                     in byte 5 instead, so the bound slot still wins
          //
          // Drawing every pass with the bound slot is what put the shop's gold
          // medallion on the window curtains: grp_01d5's 48 passes all ask for
          // global slot 3 (tex_0253, the white sheer curtain) while the entity
          // is bound to slot 22 (tex_0133). The window frames, the lantern
          // flames and the barrels were all reaching past their bound slot too.
          unsigned int passTexture = texture;
          int passSlot = object.textureSlot;
          // Packet byte 5 minus one: the CLUT bank a 4-bit page is read with.
          int passBank = 0;
          if (!untexturedPass && subdraw != nullptr)
          {
            const std::uint16_t selector = subdraw->textureSlot();
            if (selector == 0xF)
            {
              // Block 0x3D: page 9 or last frame's picture, see ShinePass.
              passTexture = shineTexture();
              passSlot = 9;
              if (passTexture == 0)
              {
                continue;
              }
            }
            else if (selector != 0)
            {
              if ((primitive.flags & 0x0800u) == 0)
              {
                if (!g_entityBoundTextureOnly)
                {
                  const std::size_t globalSlot = static_cast<std::size_t>(selector) - 1u;
                  passSlot = static_cast<int>(globalSlot);
                  passTexture = globalSlot < slotTextures.size() ? slotTextures[globalSlot] : 0u;
                }
              }
              else
              {
                // FUN_00212058:197: `+0x3C = selector + 1`, and byte 5 is
                // bank + 1 -- the FUN_00207DE8 convention -- so the selector is
                // the CSA. The area map's marker (grp_0066, all `bound+7`) is
                // the case that shows it: hardware draws it off slot 40 with
                // PSMT4 CSA 7, the red ramp, where the 8-bit read is cream.
                passBank = static_cast<int>(selector);
              }
            }
          }
          // FUN_002103D0:36 uploads a slot at or above 0x18 as PSMT4, so no
          // pass on it ever samples the 8-bit page. With 0x800 clear, byte 5 is
          // 0 or 1 (entity +0x04 bit 0x20), which both come to CSA 0.
          if (!untexturedPass && passSlot >= orphen::ported::resource::kFirstFourBitTextureSlot &&
              g_clutBankTexture)
          {
            const unsigned int banked = g_clutBankTexture(passSlot, passBank);
            if (banked != 0)
            {
              passTexture = banked;
            }
          }
          // The bit-15 branch never reaches FUN_00212058's alpha/ABE block, so
          // it draws opaque -- FUN_002129b8 plants 0xFF in the alpha byte
          // outright -- and through FUN_00212cf0, the untextured colour path.
          setTexture(untexturedPass ? 0u : passTexture);
          if (g_currentDrawProbe != nullptr)
          {
            auto &probe = *g_currentDrawProbe;
            ++probe.passes;
            probe.blendedPasses += blend ? 1u : 0u;
            if (untexturedPass)
            {
              ++probe.untexturedPasses;
            }
            else
            {
              ++probe.passSlots[passSlot];
              probe.missingTexturePasses += passTexture == 0 ? 1u : 0u;
            }
            probe.minPassAlpha = std::min(probe.minPassAlpha, passAlpha);
            probe.maxPassAlpha = std::max(probe.maxPassAlpha, passAlpha);
          }

          emit(0, subdraw, passAlpha, colourOverride);
          emit(1, subdraw, passAlpha, colourOverride);
          emit(2, subdraw, passAlpha, colourOverride);
          if (corners == 4)
          {
            emit(0, subdraw, passAlpha, colourOverride);
            emit(2, subdraw, passAlpha, colourOverride);
            emit(3, subdraw, passAlpha, colourOverride);
          }
          if (g_renderStats != nullptr)
          {
            g_renderStats->entityTriangles += corners == 4 ? 2u : 1u;
          }
        }
      }
      batchFlush();
      // The specular pass below has not been checked against the cull, so it
      // stays double-sided as before.
      glDisable(GL_CULL_FACE);
      glPopAttrib();

      // The specular pass, VU1 0x0200. FUN_00212058 appends a second GIF packet
      // -- untextured, gouraud, ABE on, additive, depth-tested but not
      // depth-written -- to any primitive whose +0x0C is non-zero, drawn in the
      // scene's light-0 colour. See SceneLighting's gleam block.
      const bool gleamDraw = g_sceneLighting != nullptr && g_sceneLighting->gleamActive;
      if (g_sceneLighting != nullptr && g_sceneLighting->gleamActive &&
          (gleamDraw || g_gleamProbes != nullptr))
      {
        GleamProbe probe;
        probe.slot = object.slot;
        probe.typeId = object.typeId;
        probe.minNormalLength = 1e9f;

        glPushAttrib(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_ENABLE_BIT |
                     GL_TEXTURE_BIT);
        glDisable(GL_TEXTURE_2D);
        glDisable(GL_ALPHA_TEST);
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE);
        // Depth-test but do not write, matching ZBUF.ZMSK on the GS state this
        // pass selects. GL_LEQUAL, not the default GL_LESS: this is the same
        // geometry at the same depth the main pass just wrote, so under LESS
        // every fragment fails and the highlight never appears. The GS has no
        // such problem -- its depth test is GEQUAL against a reversed Z, which
        // passes on equality.
        glDepthMask(GL_FALSE);
        glDepthFunc(GL_LEQUAL);

        batchReset(false);
        for (const auto &primitive : model.primitives)
        {
          // FUN_00212058:84-89 zeroes the source byte when flag bit 8 is set,
          // so a bit-8 primitive never carries the pass either. Redundant with
          // the fogByte test on every model seen so far, kept because the two
          // come from different lines of the original.
          if (primitive.skipped() || primitive.fogByte == 0 ||
              (primitive.flags & orphen::ported::model::kPrimitiveUnlit) != 0)
          {
            continue;
          }
          const std::size_t corners = primitive.cornerCount();
          bool inRange = true;
          for (std::size_t corner = 0; corner < corners; ++corner)
          {
            inRange = inRange && primitive.vertexIndices[corner] < model.vertices.size();
          }
          // VU1 0x0212 reads back the screen positions the main pass stored, so
          // a hidden corner loses this packet too.
          if (!inRange || object.touchesHiddenBone(model, primitive))
          {
            continue;
          }
          ++probe.primitivesTested;

          std::array<orphen::ported::psm2::Vec3, 4> points{};
          for (std::size_t corner = 0; corner < corners; ++corner)
          {
            points[corner] = posed(primitive.vertexIndices[corner]);
          }
          if (g_renderStats != nullptr)
          {
            g_renderStats->vertexTransforms += corners;
          }

          const auto cornerOpacity = [&](std::size_t corner) -> float {
            const std::uint16_t normalIndex =
                primitive.perVertexColour()
                    ? model.vertices[primitive.vertexIndices[corner]].normalIndex
                    : primitive.flatNormalIndex;
            float opacity = 0.0f;
            ++probe.cornersEvaluated;
            if (normalIndex < model.normals.size())
            {
              const std::uint16_t bone =
                  model.vertices[primitive.vertexIndices[corner]].boneIndex;
              if (g_renderStats != nullptr)
              {
                ++g_renderStats->lightingEvaluations;
              }
              const orphen::ported::psm2::Vec3 normal = orphen::harness::posedWorldNormal(
                  model, palette, bone, model.normals[normalIndex]);
              const float normalLength = std::sqrt(
                  normal.x * normal.x + normal.y * normal.y + normal.z * normal.z);
              probe.minNormalLength = std::min(probe.minNormalLength, normalLength);
              probe.maxNormalLength = std::max(probe.maxNormalLength, normalLength);
              const orphen::ported::psm2::Vec3 &half = g_sceneLighting->gleamDirection;
              const float dotNH =
                  normal.x * half.x + normal.y * half.y + normal.z * half.z;
              probe.maxDot = std::max(probe.maxDot, dotNH);
              // * vertexAlpha * 0.5 in GS units is * vertexAlpha / 256 once the
              // 128-is-one convention is divided out, and vertexAlpha is
              // 255 * (1 - fog).
              opacity = orphen::ported::render::SceneLighting::gleamOpacity(
                            dotNH, primitive.alphaByte, primitive.fogByte) *
                        (1.0f - fogAmountAt(points[corner].x, points[corner].y,
                                            points[corner].z)) *
                        (255.0f / 256.0f);
              // VU1 0x021C..0x0220: the same fade ceiling the main pass takes.
              opacity = std::min(opacity, g_entityFadeAlpha);
              probe.maxOpacity = std::max(probe.maxOpacity, opacity);
              if (opacity > 0.0f)
              {
                ++probe.cornersLit;
              }
            }
            return opacity;
          };

          // Every corner is evaluated whether or not the result is drawn: the
          // probe's whole job is to report the dot products, including the ones
          // that came to nothing.
          std::array<float, 4> opacities{};
          bool anyLit = false;
          for (std::size_t corner = 0; corner < corners; ++corner)
          {
            opacities[corner] = std::clamp(cornerOpacity(corner), 0.0f, 1.0f);
            anyLit = anyLit || opacities[corner] > 0.0f;
          }

          // An additive pass at alpha zero adds zero. Roughly half of the
          // 6,672 specular triangles a frame in s01_e024 are facing away from
          // the half-vector and contribute nothing, so submitting them was
          // paying full vertex cost for an invisible result.
          if (!gleamDraw || !anyLit)
          {
            continue;
          }
          if (g_renderStats != nullptr)
          {
            g_renderStats->gleamTriangles += corners == 4 ? 2u : 1u;
          }

          // /255, not the /128 the rest of the file uses. That 128 is the GS's
          // 1.0 for *texture modulation*, and this pass has TME off -- with no
          // texture the RGBAQ value is the fragment colour itself and goes into
          // the blend unit as a plain 8-bit level, where full scale is 255.
          // Using /128 here made the highlight almost exactly twice as bright
          // as the hardware and clipped its blue channel at 1.0, which skewed
          // the hue too.
          float gleamColour[4] = {
              std::min(1.0f, g_sceneLighting->gleamColour[0] / 255.0f),
              std::min(1.0f, g_sceneLighting->gleamColour[1] / 255.0f),
              std::min(1.0f, g_sceneLighting->gleamColour[2] / 255.0f),
              0.0f};
          const auto pushGleam = [&](std::size_t corner) {
            gleamColour[3] = opacities[corner];
            // Its GIF tag is PRIM 0x4D, with FGE clear: the distance is already
            // in the opacity, and the colour is never fogged.
            batchPush(points[corner], 0.0f, 0.0f, gleamColour, 0.0f);
          };

          pushGleam(0);
          pushGleam(1);
          pushGleam(2);
          if (corners == 4)
          {
            pushGleam(0);
            pushGleam(2);
            pushGleam(3);
          }
        }
        batchFlush();

        // GL_DEPTH_BUFFER_BIT in the push covers the mask and the func, but the
        // explicit restore keeps the pass readable next to its setup.
        glDepthMask(GL_TRUE);
        glDepthFunc(GL_LEQUAL);
        glPopAttrib();

        if (g_gleamProbes != nullptr)
        {
          if (probe.minNormalLength > 1e8f)
          {
            probe.minNormalLength = 0.0f;
          }
          g_gleamProbes->push_back(probe);
        }
      }

      glDisable(GL_TEXTURE_2D);
      glBindTexture(GL_TEXTURE_2D, 0);
      glDisable(GL_ALPHA_TEST);
      if (cullWasEnabled)
      {
        glEnable(GL_CULL_FACE);
      }
    }

    void drawObjectModels(const orphen::port::SceneObjectViewList &objects,
                          const std::vector<unsigned int> &slotTextures)
    {
      for (const auto &object : objects)
      {
        if (object.model != nullptr)
        {
          drawObjectModel(object, slotTextures);
        }
      }
    }

    void drawSceneObjects(const orphen::port::SceneObjectViewList &objects)
    {
      glDisable(GL_TEXTURE_2D);
      glBindTexture(GL_TEXTURE_2D, 0);
      glLineWidth(2.0f);

      for (const auto &object : objects)
      {
        if (!object.drawDebugBox)
        {
          continue;
        }
        // worldOrigin, not position: an attached entity's position fields are a
        // bone-local offset and would put its box at the world origin.
        const auto foot = toViewerSpace(object.worldOrigin);
        const float halfWidth = object.descriptorResolved ? std::max(object.radius, 0.05f) : 0.25f;
        const float height = object.descriptorResolved ? std::max(object.height, 0.1f) : 0.6f;

        if (object.descriptorResolved)
        {
          glColor3f(1.0f, 0.35f, 0.72f);
        }
        else
        {
          glColor3f(0.62f, 0.28f, 0.5f);
        }

        glBegin(GL_LINES);
        emitBoxEdges(foot.x - halfWidth, foot.y, foot.z - halfWidth,
                     foot.x + halfWidth, foot.y + height, foot.z + halfWidth);

        const float facingLength = halfWidth * 2.0f;
        glVertex3f(foot.x, foot.y + height * 0.5f, foot.z);
        glVertex3f(foot.x + std::cos(object.facingRadians) * facingLength,
                   foot.y + height * 0.5f,
                   foot.z - std::sin(object.facingRadians) * facingLength);
        glEnd();

        std::string label = "#" + std::to_string(object.slot) + " T" + hexLabel(object.typeId);
        if (object.descriptorResolved)
        {
          label += " M" + std::to_string(object.modelIndex);
        }
        else
        {
          label += " ?";
        }

        glColor3f(1.0f, 0.72f, 0.9f);
        drawBillboardLabel(label, {foot.x, foot.y + height + 0.14f, foot.z}, 0.11f);
      }

      glLineWidth(1.0f);
    }

    // The boxes the hit tests used on the last frame, red, and the volume they
    // are tested against on the lead: green, or blue while the lead cannot be
    // hit. Drawn over the models, or a blade would hide its own box.
    void drawHitBoxes(const orphen::port::SceneObjectViewList &objects)
    {
      const auto emitWorldBox = [](const std::array<float, 6> &bounds)
      {
        const auto low = toViewerSpace({bounds[0], bounds[2], bounds[4]});
        const auto high = toViewerSpace({bounds[1], bounds[3], bounds[5]});
        emitBoxEdges(low.x, low.y, low.z, high.x, high.y, high.z);
      };

      glDisable(GL_TEXTURE_2D);
      glBindTexture(GL_TEXTURE_2D, 0);
      glDisable(GL_DEPTH_TEST);
      glLineWidth(2.0f);
      glBegin(GL_LINES);
      glColor3f(1.0f, 0.1f, 0.1f);
      for (const auto &box : orphen::ported::entity::hitDebugBoxes())
      {
        emitWorldBox(box.bounds);
      }
      for (const auto &object : objects)
      {
        if (object.hurtRadius11c <= 0.0f)
        {
          continue;
        }
        object.unhittable04_10 ? glColor3f(0.3f, 0.6f, 1.0f) : glColor3f(0.2f, 1.0f, 0.3f);
        const float x = object.worldOrigin.x + object.hurtOffset110[0];
        const float y = object.worldOrigin.y + object.hurtOffset110[1];
        const float foot = object.worldOrigin.z + object.hurtOffset110[2];
        emitWorldBox({x - object.hurtRadius11c, x + object.hurtRadius11c, y - object.hurtRadius11c,
                      y + object.hurtRadius11c, foot, foot + object.hurtHeight120});
      }
      glEnd();
      glLineWidth(1.0f);
      glEnable(GL_DEPTH_TEST);
    }

    orphen::ported::psm2::Vec3 viewerVertex(const orphen::ported::psm2::Psm2RuntimeState &map,
                                            std::uint16_t vertexIndex)
    {
      return toViewerSpace(map.DAT_0035569c_sectionCRecords.at(vertexIndex).position);
    }

    void emitVertex(const orphen::ported::psm2::Psm2RuntimeState &map, std::uint16_t vertexIndex)
    {
      const auto viewerPosition = viewerVertex(map, vertexIndex);
      emitFogCoord(viewerPosition.x, viewerPosition.y, viewerPosition.z);
      glVertex3f(viewerPosition.x, viewerPosition.y, viewerPosition.z);
    }

    // FUN_0022c3d8 has already resolved the selector, so the type byte here is
    // the texture page and a negative type means the primitive is untextured
    // rather than missing.
    const orphen::ported::psm2::MaterialSlot *materialSlotForPrimitive(const orphen::ported::psm2::Psm2RuntimeState &map,
                                                                        std::size_t primitiveIndex,
                                                                        std::size_t slotIndex)
    {
      if (primitiveIndex >= map.DAT_003556ac_dRecords80.size())
      {
        return nullptr;
      }
      return &map.DAT_003556ac_dRecords80[primitiveIndex].materialSlots[slotIndex];
    }

    std::optional<std::size_t> texturePageForSlot(const orphen::ported::psm2::Psm2RuntimeState &map,
                                                  std::size_t primitiveIndex,
                                                  std::size_t slotIndex)
    {
      const auto *slot = materialSlotForPrimitive(map, primitiveIndex, slotIndex);
      if (slot == nullptr || !slot->textured())
      {
        return std::nullopt;
      }

      return slot->type;
    }

    // FUN_00211230:239-247. Primitive flag 0x4 gives each corner the section B
    // normal its own vertex names; without it all corners share the face's.
    // Adjoining 0x4 faces share vertices, so they shade as one surface.
    orphen::ported::psm2::Vec3 mapCornerNormal(const orphen::ported::psm2::Psm2RuntimeState &map,
                                               const orphen::ported::psm2::DRecord80 &record80,
                                               std::uint16_t vertex)
    {
      if ((record80.primitiveFlags & kRecord80PerVertexNormalBit) != 0 &&
          vertex < map.DAT_0035569c_sectionCRecords.size())
      {
        const std::uint16_t normalIndex = map.DAT_0035569c_sectionCRecords[vertex].sectionBIndex;
        if (normalIndex < map.DAT_003556a4_sectionBRecords.size())
        {
          return map.DAT_003556a4_sectionBRecords[normalIndex].normal;
        }
      }
      return record80.normal;
    }

    std::pair<float, float> textureCoordinateForCorner(const orphen::ported::psm2::Psm2RuntimeState &map,
                                                       const orphen::ported::psm2::TriangleRecord &triangle,
                                                       std::size_t triangleCornerIndex,
                                                       std::size_t slotIndex)
    {
      const auto *slot = materialSlotForPrimitive(map, triangle.primitiveIndex, slotIndex);
      if (slot == nullptr || !slot->textured())
      {
        return {0.0f, 0.0f};
      }

      // The 0x3E pass ignores the slot's own coordinates: VU1 0x00E7 builds one
      // from the packet normal -- FUN_00211230:242-256, `trunc(n * 126)` of the
      // section B normal under primitive flag 0x4 and of the face normal
      // otherwise -- and the projected position. The map is never skinned.
      if (isShineSlot(*slot))
      {
        const auto &record80 = map.DAT_003556ac_dRecords80[triangle.primitiveIndex];
        const std::uint16_t vertex = triangle.vertexIndices[triangleCornerIndex];
        const bool perVertexNormal = (record80.primitiveFlags & kRecord80PerVertexNormalBit) != 0;
        const orphen::ported::psm2::Vec3 normal = mapCornerNormal(map, record80, vertex);
        const orphen::ported::psm2::Vec3 packed{std::trunc(normal.x * 126.0f), std::trunc(normal.y * 126.0f),
                                                std::trunc(normal.z * 126.0f)};
        const orphen::ported::psm2::Vec3 position =
            vertex < map.DAT_0035569c_sectionCRecords.size()
                ? map.DAT_0035569c_sectionCRecords[vertex].position
                : orphen::ported::psm2::Vec3{};
        return placeShineCoordinate(vu1_00e7_shineCoordinate(packed, position, perVertexNormal));
      }

      const std::uint8_t sourceCorner = triangle.cornerIndices[triangleCornerIndex] & 3;
      // Section E byte 9 picks a UV animation track, and FUN_0020eec0 hands
      // VU1 its accumulated offset to add to these baked coordinates. Byte 9
      // is zero on all but a few hundred slots, so this is a no-op almost
      // everywhere -- but it is the whole of the rain outside the windows.
      const auto offset =
          orphen::ported::psm2::uvOffsetForMaterialByte9(map.DAT_003556f4_uvAnimation, slot->byte9);
      const float u = static_cast<float>(slot->textureCoordinates[sourceCorner * 2]) / 256.0f + offset.u;
      const float v =
          static_cast<float>(slot->textureCoordinates[sourceCorner * 2 + 1]) / 256.0f + offset.v;
      return {u, v};
    }

    // The GS treats 0x80 as fully opaque, so the fade byte divides by 128. A
    // fade of 0 means the primitive is not fading at all -- see
    // FUN_00209140's ceiling branch, which emits 0 rather than the byte.
    float alphaForFade(std::uint8_t fade)
    {
      if (fade == 0)
      {
        return 1.0f;
      }
      return std::min(1.0f, static_cast<float>(fade) / 128.0f);
    }

    void emitTexturedVertex(const orphen::ported::psm2::Psm2RuntimeState &map,
                            const orphen::ported::psm2::TriangleRecord &triangle,
                            std::size_t triangleCornerIndex,
                            std::size_t slotIndex,
                            float alpha,
                            bool modulateByFlatColour,
                            bool takesFogCeiling)
    {
      const auto &record80 = map.DAT_003556ac_dRecords80[triangle.primitiveIndex];
      const std::uint8_t corner = triangle.cornerIndices[triangleCornerIndex] & 3;

      // FUN_00211230:266-289. Textured primitives take the vertex colour
      // straight; untextured ones modulate it against the slot's flat colour
      // with a >> 6, which is why the flat colours look like 0x40 mid greys.
      // 256, not 128: applyGsTextureEnv doubles this back for a textured slot,
      // which is what lets an authored over-bright colour survive. An
      // untextured slot has no texture unit in front of it and is corrected on
      // the way out below.
      std::uint32_t colour = record80.vertexColours[corner];
      float red = static_cast<float>(colour & 0xff) / 256.0f;
      float green = static_cast<float>((colour >> 8) & 0xff) / 256.0f;
      float blue = static_cast<float>((colour >> 16) & 0xff) / 256.0f;

      // VU1 0x01b2..0x01e0. The map path is unskinned -- the microprogram's
      // per-vertex bone rotation is gated on header byte 10, which
      // FUN_00211230:191 writes as a constant zero -- so the packet normal goes
      // straight into the dot products. Byte 14 is the complement of +0x2D and
      // becomes the MAXz floor.
      //
      // Byte 15 (flags bit 13) skips the whole block, the same way flag bit 8
      // does on the entity path. No map primitive in s01_e024 sets it.
      const bool unlit = g_sceneLighting != nullptr &&
                         g_sceneLighting->applyUnlitFlag &&
                         (record80.primitiveFlags & kRecord80UnlitBit) != 0;
      if (g_sceneLighting != nullptr && g_sceneLighting->active && !unlit)
      {
        // The map path runs the *whole* dynamic light list per vertex -- VU0
        // program 0x1c reads the count at quadword 2 and the list at 3, then
        // falls into the loop at 0x52. Unlike the model path there are no
        // directional slots here; the point lights arrive only through VU1's
        // second additive term.
        orphen::ported::render::SceneLighting::DynamicContribution dynamic;
        const orphen::ported::render::SceneLighting::DynamicContribution *dynamicPointer = nullptr;
        if (g_sceneLighting->pointLightCount != 0)
        {
          const auto &world =
              map.DAT_0035569c_sectionCRecords[triangle.vertexIndices[triangleCornerIndex]].position;
          g_sceneLighting->FUN_0020b430_pointLightBytes(world, 0, dynamic.additive);
          dynamic.active = true;
          dynamicPointer = &dynamic;
        }

        float light[3];
        g_sceneLighting->modulator(
            mapCornerNormal(map, record80, triangle.vertexIndices[triangleCornerIndex]),
            g_sceneLighting->applyLightFloor
                ? orphen::ported::render::SceneLighting::floorFromSourceByte(
                      record80.staticAlpha)
                : 0.0f,
            light, dynamicPointer);
        red *= light[0];
        green *= light[1];
        blue *= light[2];
      }

      if (modulateByFlatColour)
      {
        const std::uint32_t flat = record80.materialSlots[slotIndex].flatColour();
        red *= static_cast<float>(flat & 0xff) / 64.0f;
        green *= static_cast<float>((flat >> 8) & 0xff) / 64.0f;
        blue *= static_cast<float>((flat >> 16) & 0xff) / 64.0f;
      }

      // The GS clamps its vertex colour at 255, which is x1.99 through the
      // texture function -- so the ceiling here is 255/256 and the combiner's
      // doubling turns it into that. An untextured slot never reaches the
      // combiner, so it takes the factor of two here instead and keeps the old
      // full-scale ceiling.
      const float slotScale = modulateByFlatColour ? 2.0f : 1.0f;
      const float ceiling = modulateByFlatColour ? 1.0f : 255.0f / 256.0f;
      const auto position = viewerVertex(map, triangle.vertexIndices[triangleCornerIndex]);
      const float fogAmount = fogAmountAt(position.x, position.y, position.z);
      const float vertexColour[4] = {std::min(red * slotScale, ceiling),
                                     std::min(green * slotScale, ceiling),
                                     std::min(blue * slotScale, ceiling),
                                     takesFogCeiling ? fogCeilingAlpha(alpha, fogAmount) : alpha};

      const auto [u, v] = textureCoordinateForCorner(map, triangle, triangleCornerIndex, slotIndex);
      // FUN_00211230:132: PRIM 0x0D instead of 0x2D, so FGE is clear. The
      // ceiling above is VU1's and stays.
      const bool fogged = (record80.primitiveFlags & kRecord80NoFogBit) == 0;
      batchPush(position, u, v, vertexColour, fogged ? fogAmount : 0.0f);
    }

    // What the accumulated map vertices were built under. A run of primitives
    // sharing a texture page and cull mode is one draw call, which is the whole
    // point: s01_e024's map is 407 visible primitives for 778 triangles, so
    // per-primitive batching meant 407 draws and 407 texture binds to move less
    // geometry than a single character model.
    struct MapBatchState
    {
      unsigned int texture = 0;
      bool cullDisabled = false;
      int blendMode = 0;
      bool blendEnabled = false;
      bool valid = false;
    };

    // FUN_00211230:143-158, the block that turns the PRIM word's ABE bit on. It
    // reads the *base* material slot -- byte +0x0B for flags, +0x0A for alpha --
    // and picks the same 0..3 mode number the PSC3 path uses:
    //
    //   flags & 0x70 == 0            -> 0, opaque, ABE never enabled
    //   flags & 0x40                 -> 1, alpha blend; but alpha 0x80 is fully
    //                                   opaque, so it folds back to 0
    //   flags & 0x40 == 0, & 0x10    -> 3
    //   flags & 0x40 == 0, & 0x10==0 -> 2, additive
    //
    // Line 160 then sets `plVar8[1] |= 0x40` -- PRIM bit 6, ABE -- and line 161
    // records it on the primitive as 0x40, which is the flag
    // `psm2_material_expansion` was already computing and nothing was reading.
    //
    // Asked per slot, because the block sits inside FUN_00211230's slot loop and
    // each pass carries its own flags, alpha and UVs. The `& 0x70` block is also
    // inside the `type >= 0` arm, so an untextured slot never blends however its
    // flag byte reads -- true of every untextured slot in s01_e012 and s01_e024
    // anyway, but the original is what decides it.
    int mapBlendMode(const orphen::ported::psm2::MaterialSlot &slot)
    {
      if (g_mapBlendDisabled || !slot.textured() || (slot.flags & 0x70) == 0)
      {
        return 0;
      }
      if ((slot.flags & 0x40) != 0)
      {
        return slot.alpha == 0x80 ? 0 : 1;
      }
      return (slot.flags & 0x10) != 0 ? 3 : 2;
    }

    // PRIM's ABE bit, which is *not* the mode number. FUN_00211230:162 raises it
    // for any slot whose flags name a mode and never lowers it again, so the
    // full-alpha fold two lines up rewrites only the register-block index: a
    // folded pass still blends, against ALPHA 0x44, with depth writes left on.
    // Same shape as FUN_00212058:137-141 on the PSC3 path -- see setBlendState.
    bool mapBlendEnabled(const orphen::ported::psm2::MaterialSlot &slot)
    {
      return !g_mapBlendDisabled && slot.textured() && (slot.flags & 0x70) != 0;
    }

    // The same GS reading the PSC3 path uses, because both feed VU1 programs
    // that select GS state by this mode number. See drawObjectModel's
    // setBlendState for the derivation of each case.
    void setMapBlendState(int mode, bool blend)
    {
      if (blend)
      {
        glEnable(GL_BLEND);
      }
      else
      {
        glDisable(GL_BLEND);
      }
      switch (mode)
      {
      case 2:
        glBlendFunc(GL_SRC_ALPHA, GL_ONE);
        glDepthMask(GL_FALSE);
        glDepthFunc(GL_LEQUAL);
        break;
      case 1:
      case 3:
        // Mode 3's reverse subtract needs glBlendEquation, which is not in the
        // fixed-function entry points this harness links. It falls back to
        // straight alpha so it reads as wrong rather than as missing.
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glDepthMask(GL_FALSE);
        glDepthFunc(GL_LEQUAL);
        break;
      case 0:
      default:
        // Block 0 is ALPHA 0x44 as well, and the only block with ZMSK clear.
        // ZTST is GEQUAL here too. s03_e006's far walls have a full-alpha mist
        // layer over the shine, at the depth their own base pass wrote.
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glDepthMask(GL_TRUE);
        glDepthFunc(GL_LEQUAL);
        break;
      }
    }

    // Flushes and clears the batch state, so whatever comes next starts clean.
    // Called before an entity is drawn: entities are interleaved into the map
    // by depth bucket and set their own GL state, so any map vertices still
    // accumulated have to go out first or they would be drawn after the entity
    // that was supposed to be in front of them.
    void flushMapBatch(MapBatchState &state)
    {
      batchFlush();
      if (state.cullDisabled)
      {
        glEnable(GL_CULL_FACE);
        state.cullDisabled = false;
      }
      if (state.blendMode != 0 || state.blendEnabled)
      {
        setMapBlendState(0, false);
        state.blendMode = 0;
        state.blendEnabled = false;
      }
      glDisable(GL_ALPHA_TEST);
      state.valid = false;
    }

    // One material slot of one primitive: the same geometry, this slot's texture
    // page, UVs, flat colour, alpha and blend mode. FUN_00211230's inner loop
    // builds exactly one GS packet per call of this.
    void drawPrimitiveSlot(const orphen::ported::psm2::Psm2RuntimeState &map,
                           const std::vector<unsigned int> &textureIds,
                           std::size_t primitiveIndex,
                           std::size_t slotIndex,
                           float alpha,
                           bool forceBlend,
                           bool cullingEnabled,
                           MapBatchState &state)
    {
      const orphen::ported::psm2::MaterialSlot *slot =
          materialSlotForPrimitive(map, primitiveIndex, slotIndex);

      // The 0x3E slot draws from whatever block 0x3D holds this frame -- page 9
      // or last frame's picture, see ShinePass. It is a real texture either
      // way, so it must not take the untextured path, which modulates the
      // vertex colour against `flatColour()`, the first three *UV* bytes
      // reinterpreted as a colour. That is what turned s14_e002's underwater
      // murk into flat olive slabs.
      const bool shineSlot = slot != nullptr && isShineSlot(*slot);
      if (shineSlot && shineTexture() == 0)
      {
        // Nothing to sample: the first frame of a scene before a capture
        // exists, or a scene with no page 9. On the console the block always
        // holds something; here the honest stand-in is to leave the pass out,
        // because an additive pass with no source is the one thing it can
        // never be.
        return;
      }

      const std::optional<std::size_t> texturePage =
          shineSlot ? std::nullopt : texturePageForSlot(map, primitiveIndex, slotIndex);
      const bool hasTexture = shineSlot ||
                              (texturePage.has_value() && *texturePage < textureIds.size() &&
                               textureIds[*texturePage] != 0);
      const unsigned int texture = shineSlot    ? shineTexture()
                                   : hasTexture ? textureIds[*texturePage]
                                                : 0u;
      const bool modulate = !hasTexture;
      const auto &record80 = map.DAT_003556ac_dRecords80[primitiveIndex];
      const bool twoSided = (record80.primitiveFlags & kRecord80TwoSidedBit) != 0;
      const bool wantCullDisabled = cullingEnabled && twoSided;

      // FUN_00211230:143-158. The slot's own alpha rides in the vertex colour
      // alongside the occlusion fade, the way the GS gets it from the vertex
      // rather than from a register.
      int blendMode = slot != nullptr ? mapBlendMode(*slot) : 0;
      bool blend = slot != nullptr && mapBlendEnabled(*slot);
      if (blend)
      {
        // 0x80 is the GS's fully-opaque, so the divisor is 128 and not 255.
        // Read whenever the slot names a mode, not only when the mode survives
        // the fold: `plVar8[4]` is written before the fold, and the folded case
        // is 0x80 anyway, so the two agree. The occlusion fade is a ceiling on
        // it, not a factor: the map shares VU1 0x01EF with the entities.
        alpha = std::min(alpha, static_cast<float>(slot->alpha) / 128.0f);
      }
      // A map primitive held down by DAT_00355700 has to blend whatever its
      // material slot says, exactly the way a fading entity does two hundred
      // lines up -- and for the same reason: the fade rides in the vertex alpha
      // here, and an opaque primitive never reads it. Without this the chest
      // cutscene's fade cap of 3 was computed, emitted, folded into the vertex
      // colour and then thrown away, so the room the cutscene means to black
      // out stayed fully lit behind the item.
      if (!blend && forceBlend)
      {
        blend = true;
        blendMode = 1;
      }

      const bool takesFogCeiling = blendMode != 0 || forceBlend;

      // The fade alpha rides in the vertex colour, so it is not part of the
      // key -- only the things that are actual GL state are.
      if (!state.valid || state.texture != texture ||
          state.cullDisabled != wantCullDisabled || state.blendMode != blendMode ||
          state.blendEnabled != blend)
      {
        batchFlush();

        if (state.blendMode != blendMode || state.blendEnabled != blend || !state.valid)
        {
          setMapBlendState(blendMode, blend);
          state.blendMode = blendMode;
          state.blendEnabled = blend;
        }

        // The same cutout discard drawObjectModel does, for the same reason:
        // the GS alpha test is one piece of context state, so it covers the map
        // passes as well as the model passes. Only exactly-zero alpha is
        // dropped, which is what a cutout texture stores in its surround.
        //
        // The map path needs it *because* its blend state is now explicit. It
        // used to inherit whatever the last entity subdraw left enabled, and an
        // inherited alpha blend hid a cutout's transparent texels by accident --
        // which is why s01_e024's hanging chains looked right while they were
        // also translucent enough to see the floor through. With mapBlendMode
        // correctly reporting these primitives as opaque (slot 0 is f=0x00),
        // nothing removed the surround any more and every chain link came back
        // as a black stair-stepped slab.
        glEnable(GL_ALPHA_TEST);
        glAlphaFunc(GL_GREATER, 0.0f);

        if (texture != 0)
        {
          glEnable(GL_TEXTURE_2D);
          glBindTexture(GL_TEXTURE_2D, texture);
        }
        else
        {
          glDisable(GL_TEXTURE_2D);
          glBindTexture(GL_TEXTURE_2D, 0);
        }
        if (wantCullDisabled != state.cullDisabled)
        {
          if (wantCullDisabled)
          {
            glDisable(GL_CULL_FACE);
          }
          else
          {
            glEnable(GL_CULL_FACE);
          }
        }

        state.texture = texture;
        state.cullDisabled = wantCullDisabled;
        state.valid = true;
        batchReset(texture != 0);

        if (g_renderStats != nullptr)
        {
          ++g_renderStats->mapBatches;
          ++g_renderStats->mapTextureBinds;
        }
      }

      if (g_renderStats != nullptr)
      {
        g_renderStats->mapTriangles += record80.triangleCount;
      }

      for (std::size_t offset = 0; offset < record80.triangleCount; ++offset)
      {
        const auto &triangle = map.drawTriangles[record80.firstTriangle + offset];
        emitTexturedVertex(map, triangle, 0, slotIndex, alpha, modulate, takesFogCeiling);
        emitTexturedVertex(map, triangle, 1, slotIndex, alpha, modulate, takesFogCeiling);
        emitTexturedVertex(map, triangle, 2, slotIndex, alpha, modulate, takesFogCeiling);
      }
    }

    // FUN_00211230:104-360. The slot loop, and the reason a curtain that should
    // read as sheer white read as the pattern printed on its base layer: the
    // original draws **a pass per present material slot**, not just slot 0.
    // `-2 < type` (line 111) is the same test as MaterialSlot::present(), so an
    // untextured slot still gets its pass -- it just carries a flat colour
    // instead of a page.
    //
    // s01_e012 leans on this: 202 of its 3948 primitives carry two slots and 68
    // carry three. Drawing only the first left the second and third layers --
    // most of them additive at f=0x20 -- off the screen entirely.
    void drawPrimitive(const orphen::ported::psm2::Psm2RuntimeState &map,
                       const std::vector<unsigned int> &textureIds,
                       std::size_t primitiveIndex,
                       float alpha,
                       bool forceBlend,
                       bool cullingEnabled,
                       MapBatchState &state)
    {
      const auto &record80 = map.DAT_003556ac_dRecords80[primitiveIndex];
      if (g_renderStats != nullptr)
      {
        ++g_renderStats->mapPrimitives;
      }

      for (std::size_t slotIndex = 0; slotIndex < record80.materialSlots.size(); ++slotIndex)
      {
        if (!record80.materialSlots[slotIndex].present())
        {
          continue;
        }
        drawPrimitiveSlot(map, textureIds, primitiveIndex, slotIndex, alpha, forceBlend,
                          cullingEnabled, state);
        if (g_mapBaseSlotOnly)
        {
          break;
        }
      }
    }

    // FUN_0020C290 -> FUN_0020C2F0, the four background models. The quads are
    // already in world space; everything left is the state the backdrop's own
    // VU1 program (MSCAL 0x228) applies and the map's does not.
    //
    // Depth: its vertices reach the GS at Z = 2 with ZBUF.ZMSK set, which is
    // "behind everything, and never write". Drawn first with the test and the
    // mask both off, which is the same picture.
    //
    // Fog: PRIM.FGE is clear on every backdrop draw and set on every map one,
    // so the cylinder does not fade into the fog colour the way the world does.
    //
    // Culling: the model is a closed shell seen from inside, and its winding is
    // whatever the authoring tool left. The original has no culling hardware
    // and its VU1 backface test is in the map program, not this one, so nothing
    // here is ever dropped for facing away.
    void drawBackgroundQuads(const std::vector<orphen::ported::render::BackgroundQuad> &quads,
                             const std::vector<unsigned int> &textureIds,
                             const std::array<float, 16> &projection)
    {
      if (quads.empty())
      {
        return;
      }

      // **Its own projection.** The world is drawn with a far plane of
      // `drawDistance + 8` -- 28 units in s01_e013 -- and this model is 35
      // across and reaches 50 from the eye, so the frustum the map uses clips
      // every one of its primitives away. The original has no such plane in
      // reach of it: the backdrop's VU1 program hands the GS a fixed Z and the
      // map's draw-distance test never sees the model at all. The caller passes
      // the same camera with the far plane pushed out instead, which costs
      // nothing here because this pass neither tests nor writes depth.
      glMatrixMode(GL_PROJECTION);
      glPushMatrix();
      glLoadMatrixf(projection.data());
      glMatrixMode(GL_MODELVIEW);

      const GLboolean cullWasEnabled = glIsEnabled(GL_CULL_FACE);
      const GLboolean fogWasEnabled = glIsEnabled(GL_FOG);
      const GLboolean depthWasEnabled = glIsEnabled(GL_DEPTH_TEST);
      glDisable(GL_CULL_FACE);
      glDisable(GL_FOG);
      glDisable(GL_DEPTH_TEST);
      glDepthMask(GL_FALSE);
      glEnable(GL_TEXTURE_2D);

      unsigned int boundTexture = 0;
      int currentMode = -1;
      bool texturingOn = true;
      applyGsTextureEnv(true);

      for (const auto &quad : quads)
      {
        const bool textured = quad.textureSlot >= 0;
        if (textured)
        {
          const auto page = static_cast<std::size_t>(quad.textureSlot);
          if (page >= textureIds.size() || textureIds[page] == 0)
          {
            continue;
          }
          if (textureIds[page] != boundTexture)
          {
            boundTexture = textureIds[page];
            glBindTexture(GL_TEXTURE_2D, boundTexture);
          }
        }
        if (textured != texturingOn)
        {
          texturingOn = textured;
          if (texturingOn)
          {
            glEnable(GL_TEXTURE_2D);
          }
          else
          {
            glDisable(GL_TEXTURE_2D);
          }
          applyGsTextureEnv(texturingOn);
        }
        if (quad.blendMode != currentMode)
        {
          currentMode = quad.blendMode;
          if (currentMode == 0)
          {
            glDisable(GL_BLEND);
          }
          else
          {
            setMapBlendState(currentMode, true);
          }
          // setMapBlendState restores the depth mask; this pass never writes.
          glDepthMask(GL_FALSE);
        }

        // rgb divided by 256 against GL_RGB_SCALE 2, the same split the map
        // vertices take so a channel above 0x80 can still brighten the texel.
        // Alpha is a plain 0..1 where the GS's 0x80 is opaque.
        glColor4f(static_cast<float>(quad.colour[0]) / 256.0f,
                  static_cast<float>(quad.colour[1]) / 256.0f,
                  static_cast<float>(quad.colour[2]) / 256.0f,
                  static_cast<float>(quad.colour[3]) / 128.0f);
        glBegin(GL_TRIANGLE_FAN);
        for (std::size_t corner = 0; corner < quad.cornerCount; ++corner)
        {
          if (texturingOn)
          {
            glTexCoord2f(quad.u[corner] / 256.0f, quad.v[corner] / 256.0f);
          }
          const auto position = toViewerSpace(quad.corner[corner]);
          glVertex3f(position.x, position.y, position.z);
        }
        glEnd();
      }

      glColor4f(1.0f, 1.0f, 1.0f, 1.0f);
      glDisable(GL_BLEND);
      glDepthMask(GL_TRUE);
      applyGsTextureEnv(false);
      glMatrixMode(GL_PROJECTION);
      glPopMatrix();
      glMatrixMode(GL_MODELVIEW);
      if (depthWasEnabled)
      {
        glEnable(GL_DEPTH_TEST);
      }
      if (fogWasEnabled)
      {
        glEnable(GL_FOG);
      }
      if (cullWasEnabled)
      {
        glEnable(GL_CULL_FACE);
      }
    }

    // Back to front over the depth buckets the visibility pass produced.
    // Both lists are ordered far to near by bucket, so this walks them
    // together the way the original walks its one shared bucket table: an
    // entity is drawn at its depth among the map's primitives, not after them.
    void drawMap(const orphen::ported::psm2::Psm2RuntimeState &map,
                 const std::vector<unsigned int> &textureIds,
                 const std::vector<orphen::ported::render::MapDrawItem> &drawList,
                 bool cullingEnabled,
                 const orphen::port::SceneObjectViewList &objects,
                 const std::vector<orphen::ported::render::EntityDrawItem> &entityDrawList,
                 const std::vector<unsigned int> &slotTextures,
                 const std::vector<orphen::ported::render::DepthBlurPass> &depthBlurPasses,
                 const std::function<void(const orphen::ported::render::DepthBlurPass &)> &drawDepthBlur)
    {
      MapBatchState batchState;
      std::size_t entityCursor = 0;
      std::size_t blurCursor = 0;
      const auto drawEntitiesUpTo = [&](int bucket) {
        if (entityCursor < entityDrawList.size() &&
            entityDrawList[entityCursor].depthBucket <= bucket)
        {
          flushMapBatch(batchState);
        }
        while (entityCursor < entityDrawList.size() &&
               entityDrawList[entityCursor].depthBucket <= bucket)
        {
          // Timed here rather than inside drawObjectModel so the map's own cost
          // can be had by subtraction: the two are interleaved by depth bucket
          // and cannot be timed as separate spans.
          PhaseTimer timer(g_renderStats != nullptr ? &g_renderStats->entityDrawMicros
                                                    : nullptr);
          drawObjectModel(objects[entityDrawList[entityCursor].viewIndex], slotTextures);
          ++entityCursor;
        }
      };

      // A blur pass goes ahead of everything in its own bucket, and after every
      // farther one.
      const auto advanceTo = [&](int bucket) {
        while (blurCursor < depthBlurPasses.size() &&
               depthBlurPasses[blurCursor].depthBucket <= bucket)
        {
          drawEntitiesUpTo(depthBlurPasses[blurCursor].depthBucket - 1);
          flushMapBatch(batchState);
          drawDepthBlur(depthBlurPasses[blurCursor]);
          ++blurCursor;
        }
        drawEntitiesUpTo(bucket);
      };

      for (const auto &item : drawList)
      {
        advanceTo(item.depthBucket);
        drawPrimitive(map, textureIds, item.primitiveIndex, alphaForFade(item.fade),
                      item.globalFadeCapped, cullingEnabled, batchState);
      }
      // Anything nearer than the last map primitive. The overlay bucket is
      // left for render(), which puts it among the 2D entries.
      advanceTo(orphen::ported::render::entityDraw::kMaximumBucket);
      flushMapBatch(batchState);

      glDisable(GL_TEXTURE_2D);
      glBindTexture(GL_TEXTURE_2D, 0);
    }

    // The whole map, unsorted and opaque. Used by the free-fly viewer, which
    // has no player and so no occlusion fade to compute.
    void drawMapUnsorted(const orphen::ported::psm2::Psm2RuntimeState &map, const std::vector<unsigned int> &textureIds)
    {
      MapBatchState batchState;
      for (std::size_t primitiveIndex = 0; primitiveIndex < map.DAT_003556ac_dRecords80.size(); ++primitiveIndex)
      {
        if ((map.DAT_003556ac_dRecords80[primitiveIndex].primitiveFlags & kRecord80HiddenBit) != 0)
        {
          continue;
        }
        drawPrimitive(map, textureIds, primitiveIndex, 1.0f, false, false, batchState);
      }
      flushMapBatch(batchState);

      glDisable(GL_TEXTURE_2D);
      glBindTexture(GL_TEXTURE_2D, 0);
    }

    orphen::ported::psm2::Vec3 boundsCenter(const orphen::ported::psm2::Bounds3 &bounds)
    {
      return {(bounds.min.x + bounds.max.x) * 0.5f,
              (bounds.min.y + bounds.max.y) * 0.5f,
              (bounds.min.z + bounds.max.z) * 0.5f};
    }

    float boundsRadius(const orphen::ported::psm2::Bounds3 &bounds)
    {
      const float spanX = bounds.max.x - bounds.min.x;
      const float spanY = bounds.max.y - bounds.min.y;
      const float spanZ = bounds.max.z - bounds.min.z;
      return std::max({spanX, spanY, spanZ}) * 0.75f + 5.0f;
    }

    bool sameScene(McbSceneSelection left, McbSceneSelection right)
    {
      return left.section == right.section && left.entry == right.entry;
    }

    void printLoadedStats(const std::string &source, const orphen::ported::psm2::Psm2Stats &stats, std::size_t texturePageCount)
    {
      std::cout << "[psm2] loaded " << source
                << " positions=" << stats.positionRecordCount
                << " sectionB=" << stats.sectionBRecordCount
                << " primitives=" << stats.primitiveRecordCount
                << " triangles=" << stats.triangleCount
                << " skipped=" << stats.skippedPrimitiveCount
                << " textures=" << texturePageCount << '\n';
    }

  } // namespace

  // The story map starts the game over under one GL context, so what is left
  // here would pile up.
  MapViewer::~MapViewer()
  {
    releaseUploadedTextures();
    releaseSlotTextures();
    releaseGalleryTextures();
    for (const unsigned int texture : {frameFeedbackTexture_, depthBlurTexture_})
    {
      if (texture != 0)
      {
        glDeleteTextures(1, &texture);
      }
    }
  }

  void MapViewer::loadDecodedPsm2(const std::filesystem::path &path)
  {
    const std::vector<std::uint8_t> bytes = readBinaryFile(path);
    map_ = orphen::ported::psm2::loadDecodedPsm2(bytes);
    loadedSourceDescription_ = path.string();
    discRoot_.clear();
    discScenes_.clear();
    currentDiscSceneIndex_ = 0;
    sceneResources_.reset();
    setTexturePages({});
    ++loadedMapGeneration_;
    resetCamera();
  }

  void MapViewer::loadDiscSceneMap(const std::filesystem::path &discRoot, McbSceneSelection selection)
  {
    discRoot_ = discRoot;
    discScenes_ = listPopulatedMcbScenes(discRoot_);

    const auto selectedScene = std::find_if(discScenes_.begin(), discScenes_.end(), [selection](McbSceneSelection scene)
                                            { return sameScene(scene, selection); });
    if (selectedScene == discScenes_.end())
    {
      throw std::runtime_error("selected MCB scene slot is empty: " + sceneName(selection));
    }

    loadDiscSceneAtIndex(static_cast<std::size_t>(selectedScene - discScenes_.begin()));
  }

  bool MapViewer::cycleDiscScene(int direction)
  {
    if (discRoot_.empty() || discScenes_.empty() || direction == 0)
    {
      return false;
    }

    const std::size_t sceneCount = discScenes_.size();
    std::size_t nextSceneIndex = currentDiscSceneIndex_;

    for (std::size_t attempt = 0; attempt < sceneCount; ++attempt)
    {
      nextSceneIndex = direction > 0
                           ? (nextSceneIndex + 1) % sceneCount
                           : (nextSceneIndex + sceneCount - 1) % sceneCount;
      try
      {
        loadDiscSceneAtIndex(nextSceneIndex);
        if (map_.has_value())
        {
          printLoadedStats(loadedSourceDescription_, map_->stats, texturePages_.size());
        }
        return true;
      }
      catch (const std::exception &error)
      {
        std::cerr << "[psm2] skipping " << sceneName(discScenes_[nextSceneIndex]) << ": " << error.what() << '\n';
      }
    }

    return false;
  }

  void MapViewer::loadDiscSceneAtIndex(std::size_t sceneIndex)
  {
    if (sceneIndex >= discScenes_.size())
    {
      throw std::out_of_range("disc scene index outside loaded scene list");
    }

    const McbSceneSelection selection = discScenes_[sceneIndex];
    sceneResources_ = SceneResourceProvider::loadFromDisc(discRoot_, selection);
    LoadedDiscMap loadedMap = loadFirstPsm2FromSceneResources(*sceneResources_);
    orphen::ported::psm2::Psm2RuntimeState loadedPsm2 = orphen::ported::psm2::loadDecodedPsm2(loadedMap.decodedPsm2);
    setTexturePages(std::move(loadedMap.texturePages));
    map_ = std::move(loadedPsm2);
    loadedSourceDescription_ = sceneName(selection) + " map_" + loadedMap.resourceIdHex;
    currentDiscSceneIndex_ = sceneIndex;
    ++loadedMapGeneration_;
    resetCamera();
  }

  void MapViewer::setSceneObjectViews(orphen::port::SceneObjectViewList objects)
  {
    sceneObjectViews_ = std::move(objects);
  }

  void MapViewer::setLeadPlayerView(std::optional<orphen::port::PlayerViewState> playerView)
  {
    if (!playerView.has_value())
    {
      leadPlayerView_.reset();
      return;
    }

    leadPlayerView_ = std::move(playerView);
    cameraTarget_ = toViewerSpace(leadPlayerView_->position);
  }

  void MapViewer::setFollowCameraPose(const orphen::ported::camera::CameraPose &pose)
  {
    followCameraPose_ = pose;
  }

  void MapViewer::setRenderCamera(const orphen::ported::render::ViewProjection &viewProjection)
  {
    renderCamera_ = viewProjection;
  }

  void MapViewer::setShineSource(std::uint8_t cGpffffb6f0)
  {
    cGpffffb6f0_shineSource_ = cGpffffb6f0;
  }

  void MapViewer::setMapDrawList(std::vector<orphen::ported::render::MapDrawItem> drawList)
  {
    mapDrawList_ = std::move(drawList);
  }

  void MapViewer::setDrawDistance(float drawDistance)
  {
    drawDistance_ = drawDistance;
  }

  void MapViewer::setGleamDirection(const orphen::ported::psm2::Vec3 &forward)
  {
    // lightDirection[0] already holds -DAT_003439c8, so the microprogram's
    // -(forward + DAT_003439c8) is lightDirection[0] - forward.
    const auto &lightDirection = sceneLighting_.lightDirection[0];
    orphen::ported::psm2::Vec3 half{lightDirection.x - forward.x,
                                    lightDirection.y - forward.y,
                                    lightDirection.z - forward.z};
    const float lengthSquared =
        half.x * half.x + half.y * half.y + half.z * half.z;
    if (lengthSquared > 0.0f)
    {
      const float scale = 1.0f / std::sqrt(lengthSquared);
      half.x *= scale;
      half.y *= scale;
      half.z *= scale;
    }
    sceneLighting_.gleamDirection = half;
  }

  // 0..255 per channel, not the 0..0x80 the vertex colours use: FUN_0026f108
  // sets this same global to 0xfed261, and 0xfe does not fit the halved
  // convention.
  void MapViewer::setFogColour(std::uint32_t packedRgb)
  {
    fogColourPacked_ = packedRgb & 0xFFFFFFu;
    fogColour_[0] = static_cast<float>((packedRgb >> 16) & 0xFF) / 255.0f;
    fogColour_[1] = static_cast<float>((packedRgb >> 8) & 0xFF) / 255.0f;
    fogColour_[2] = static_cast<float>(packedRgb & 0xFF) / 255.0f;
  }

  void MapViewer::setClearColour(std::uint32_t packedRgb)
  {
    clearColourPacked_ = packedRgb & 0xFFFFFFu;
  }

  void MapViewer::setFogBand(float nearDistance, float farDistance)
  {
    fogNear_ = nearDistance;
    fogFar_ = farDistance;
  }

  void MapViewer::setSceneLighting(const orphen::ported::render::SceneLighting &lighting)
  {
    sceneLighting_ = lighting;
  }

  // The band is DAT_0035567c..DAT_00355680 and the colour DAT_00355678, all
  // carried in from the scene environment block rather than derived here --
  // FUN_0022a418 seeds them and the scene script overrides through 0xB9/0xBB.
  // The falloff across the band is linear in 1/z, not in distance; see
  // emitFogCoord, which supplies the curve per vertex when glFogCoordf is
  // reachable and leaves GL to do the blend.
  void MapViewer::applyFogState(bool enabled) const
  {
    const float fogStart = fogNear_;
    const float fogEnd = fogFar_;
    g_vertexFog.active = false;
    if (!enabled || fogStart <= 0.0f || fogStart >= fogEnd)
    {
      glDisable(GL_FOG);
      return;
    }

    const GLfloat fogColour[4] = {fogColour_[0], fogColour_[1], fogColour_[2], 1.0f};
    glFogi(GL_FOG_MODE, GL_LINEAR);
    glFogfv(GL_FOG_COLOR, fogColour);

    const bool haveFogCoord = orphen::port::gl::loadFogCoordExtension();

    static bool reportedFogPath = false;
    if (!reportedFogPath)
    {
      reportedFogPath = true;
      std::cout << "[render] fog " << fogStart << ".." << fogEnd
                << " colour 0x" << std::hex << fogColourPacked_ << std::dec
                << (haveFogCoord ? " curve 1/z (glFogCoordf)"
                                 : " curve linear (glFogCoordf unavailable)")
                << '\n';
    }

    if (haveFogCoord)
    {
      // emitFogCoord hands over the finished 0..1 fade, so GL's ramp
      // f = (end - c) / (end - start) reduces to f = 1 - c.
      glFogi(static_cast<GLenum>(orphen::port::gl::kFogCoordinateSource),
             static_cast<GLint>(orphen::port::gl::kFogCoordinate));
      glFogf(GL_FOG_START, 0.0f);
      glFogf(GL_FOG_END, 1.0f);

      // Eye-space depth is row 2 of the modelview, which render() has already
      // snapshotted for the click probe. Column-major, so the row's four terms
      // are elements 2, 6, 10 and 14.
      g_vertexFog.depthRow[0] = probeModelView_[2];
      g_vertexFog.depthRow[1] = probeModelView_[6];
      g_vertexFog.depthRow[2] = probeModelView_[10];
      g_vertexFog.depthRow[3] = probeModelView_[14];
      g_vertexFog.inverseNear = 1.0f / fogStart;
      g_vertexFog.inverseSpan = 1.0f / (1.0f / fogStart - 1.0f / fogEnd);
      g_vertexFog.active = true;
    }
    else
    {
      // No 1.4 entry point: GL's linear-in-distance ramp over the same band.
      // Thinner than the hardware's near the camera, but the band is right.
      glFogf(GL_FOG_START, fogStart);
      glFogf(GL_FOG_END, fogEnd);
    }

    glEnable(GL_FOG);
  }

  void MapViewer::setScreenFadeOverlay(std::uint32_t packedRgb, std::uint8_t alpha)
  {
    screenFadeRgb_ = packedRgb;
    screenFadeAlpha_ = alpha;
  }

  void MapViewer::setHudQuads(std::vector<orphen::ported::render::HudQuad> quads)
  {
    hudQuads_ = std::move(quads);
  }

  void MapViewer::setDialogueSprites(std::vector<orphen::ported::text::DialogueSprite> sprites)
  {
    dialogueSprites_ = std::move(sprites);
  }

  MapViewer::ScreenFit MapViewer::originalScreenFit(int framebufferWidth, int framebufferHeight) const
  {
    namespace debugText = orphen::ported::debug::text;
    // The free viewer has no 4:3 box -- the whole window is its picture.
    const bool useOriginalCamera = leadPlayerView_.has_value() && renderCamera_.has_value();
    const ViewportRect view = useOriginalCamera
                                  ? gameViewportRect(framebufferWidth, framebufferHeight)
                                  : ViewportRect{0, 0, framebufferWidth, framebufferHeight};

    ScreenFit fit;
    // The rect is in GL's bottom-up window space; these overlays draw under a
    // top-left ortho, so flip the origin over.
    fit.offsetX = static_cast<float>(view.x);
    fit.offsetY = static_cast<float>(framebufferHeight - (view.y + view.height));
    fit.scaleX = static_cast<float>(view.width) / debugText::kScreenWidth;
    fit.scaleY = static_cast<float>(view.height) / debugText::kScreenHeight;
    return fit;
  }

  // FUN_0025cfb8's two sprites: entry x = -320 and width 640, so the full width
  // of the screen, and a height of `iGpffffbd8c >> 5` each. The bottom one is
  // entry y = height - 224 (screen y 448 - height) and the top one entry y = 224
  // (screen y 0). Untextured, blending off, colour 0xFF000000 -- flat black.
  void MapViewer::drawLetterboxBars(int framebufferWidth, int framebufferHeight) const
  {
    if (letterboxBarHeight_ <= 0 || framebufferWidth <= 0 || framebufferHeight <= 0)
    {
      return;
    }

    namespace debugText = orphen::ported::debug::text;
    const ScreenFit fit = originalScreenFit(framebufferWidth, framebufferHeight);
    const float height = static_cast<float>(letterboxBarHeight_) * fit.scaleY;
    const float left = fit.offsetX;
    const float right = fit.offsetX + debugText::kScreenWidth * fit.scaleX;
    const float topBarBottom = fit.offsetY + height;
    const float bottomBarTop = fit.offsetY + debugText::kScreenHeight * fit.scaleY - height;
    const float bottomBarBottom = fit.offsetY + debugText::kScreenHeight * fit.scaleY;

    glMatrixMode(GL_PROJECTION);
    glPushMatrix();
    glLoadIdentity();
    glOrtho(0.0, static_cast<double>(framebufferWidth), static_cast<double>(framebufferHeight), 0.0, -1.0, 1.0);
    glMatrixMode(GL_MODELVIEW);
    glPushMatrix();
    glLoadIdentity();

    const GLboolean depthWasEnabled = glIsEnabled(GL_DEPTH_TEST);
    const GLboolean textureWasEnabled = glIsEnabled(GL_TEXTURE_2D);
    const GLboolean fogWasEnabled = glIsEnabled(GL_FOG);
    const GLboolean blendWasEnabled = glIsEnabled(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_TEXTURE_2D);
    glDisable(GL_FOG);
    glDisable(GL_BLEND);

    glColor4f(0.0f, 0.0f, 0.0f, 1.0f);
    glBegin(GL_QUADS);
    glVertex2f(left, fit.offsetY);
    glVertex2f(right, fit.offsetY);
    glVertex2f(right, topBarBottom);
    glVertex2f(left, topBarBottom);

    glVertex2f(left, bottomBarTop);
    glVertex2f(right, bottomBarTop);
    glVertex2f(right, bottomBarBottom);
    glVertex2f(left, bottomBarBottom);
    glEnd();
    glColor4f(1.0f, 1.0f, 1.0f, 1.0f);

    if (blendWasEnabled == GL_TRUE)
    {
      glEnable(GL_BLEND);
    }
    if (fogWasEnabled == GL_TRUE)
    {
      glEnable(GL_FOG);
    }
    if (textureWasEnabled == GL_TRUE)
    {
      glEnable(GL_TEXTURE_2D);
    }
    if (depthWasEnabled == GL_TRUE)
    {
      glEnable(GL_DEPTH_TEST);
    }

    glMatrixMode(GL_MODELVIEW);
    glPopMatrix();
    glMatrixMode(GL_PROJECTION);
    glPopMatrix();
    glMatrixMode(GL_MODELVIEW);
  }

  // A slot at or above 0x18 is a 4-bit page on the GS and its 16-entry CLUT is
  // chosen per draw. GL has no CSA, so each bank the frame asks for becomes its
  // own RGBA texture -- built once and kept until the slot cache turns over.
  unsigned int MapViewer::clutBankTexture(int slot, int bank) const
  {
    if (textureSlots_ == nullptr || slot < 0 || bank < 0 ||
        bank >= orphen::ported::resource::kClutBankCount ||
        static_cast<std::size_t>(slot) >= orphen::ported::resource::kTextureSlotCount)
    {
      return 0;
    }
    const unsigned int key = (static_cast<unsigned int>(slot) << 8) | static_cast<unsigned int>(bank);
    const auto existing = clutBankTextureIds_.find(key);
    if (existing != clutBankTextureIds_.end())
    {
      return existing->second;
    }

    const auto &texture = textureSlots_->slot(static_cast<std::size_t>(slot)).texture;
    const std::vector<std::uint8_t> pixels = texture.clutBankPixels(bank);
    if (pixels.empty())
    {
      clutBankTextureIds_.emplace(key, 0u);
      return 0;
    }

    GLuint textureId = 0;
    glGenTextures(1, &textureId);
    glBindTexture(GL_TEXTURE_2D, textureId);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, texture.width, texture.height, 0, GL_RGBA,
                 GL_UNSIGNED_BYTE, pixels.data());
    clutBankTextureIds_.emplace(key, static_cast<unsigned int>(textureId));
    return textureId;
  }

  // FUN_00255CE8. Four corners at +-320 and +-224 -- the whole 640x448 virtual
  // screen -- with rgb 0 and the alpha the caller passes, and mode word 0x44180
  // so the blend is ordinary source-alpha. FUN_00207DE8:130-141 halves the
  // alpha of an untextured packet on the way to the GS, where 0x80 is 1.0, so
  // 0xFF reaches the hardware as 0x7F and covers what is under it completely.
  //
  // FUN_002D7038's veil is the same packet with a colour.
  void MapViewer::drawWorldUnderlay(std::uint32_t rgb, float alpha) const
  {
    if (alpha <= 0.0f)
    {
      return;
    }

    glMatrixMode(GL_PROJECTION);
    glPushMatrix();
    glLoadIdentity();
    glOrtho(0.0, 1.0, 1.0, 0.0, -1.0, 1.0);
    glMatrixMode(GL_MODELVIEW);
    glPushMatrix();
    glLoadIdentity();

    const GLboolean depthWasEnabled = glIsEnabled(GL_DEPTH_TEST);
    const GLboolean textureWasEnabled = glIsEnabled(GL_TEXTURE_2D);
    const GLboolean fogWasEnabled = glIsEnabled(GL_FOG);
    const GLboolean cullWasEnabled = glIsEnabled(GL_CULL_FACE);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_TEXTURE_2D);
    glDisable(GL_FOG);
    glDisable(GL_CULL_FACE);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

    glColor4f(static_cast<float>((rgb >> 16) & 0xFF) / 255.0f, static_cast<float>((rgb >> 8) & 0xFF) / 255.0f,
              static_cast<float>(rgb & 0xFF) / 255.0f, alpha);
    glBegin(GL_QUADS);
    glVertex2f(0.0f, 0.0f);
    glVertex2f(1.0f, 0.0f);
    glVertex2f(1.0f, 1.0f);
    glVertex2f(0.0f, 1.0f);
    glEnd();
    glColor4f(1.0f, 1.0f, 1.0f, 1.0f);

    if (cullWasEnabled == GL_TRUE)
    {
      glEnable(GL_CULL_FACE);
    }
    if (fogWasEnabled == GL_TRUE)
    {
      glEnable(GL_FOG);
    }
    if (textureWasEnabled == GL_TRUE)
    {
      glEnable(GL_TEXTURE_2D);
    }
    if (depthWasEnabled == GL_TRUE)
    {
      glEnable(GL_DEPTH_TEST);
    }

    glMatrixMode(GL_MODELVIEW);
    glPopMatrix();
    glMatrixMode(GL_PROJECTION);
    glPopMatrix();
    glMatrixMode(GL_MODELVIEW);
  }

  void MapViewer::drawScreenOverlayQuad(const ViewportRect &gameView,
                                        std::uint32_t packedRgb,
                                        std::uint8_t alpha) const
  {
    // **Only over the game's picture.** The original's sprite is a GS
    // primitive inside the 640x224 frame; there is nothing outside that frame
    // for it to cover. The port's frame is the letterboxed 4:3 box, so the
    // quad is scissored to it and the bars stay the window's own colour --
    // drawn full-window, the fade to white washed the bars out too.
    const GLboolean scissorWasEnabled = glIsEnabled(GL_SCISSOR_TEST);
    GLint previousScissor[4] = {0, 0, 0, 0};
    glGetIntegerv(GL_SCISSOR_BOX, previousScissor);
    glEnable(GL_SCISSOR_TEST);
    glScissor(gameView.x, gameView.y, gameView.width, gameView.height);

    glMatrixMode(GL_PROJECTION);
    glPushMatrix();
    glLoadIdentity();
    glOrtho(0.0, 1.0, 1.0, 0.0, -1.0, 1.0);
    glMatrixMode(GL_MODELVIEW);
    glPushMatrix();
    glLoadIdentity();

    const GLboolean depthWasEnabled = glIsEnabled(GL_DEPTH_TEST);
    const GLboolean textureWasEnabled = glIsEnabled(GL_TEXTURE_2D);
    const GLboolean fogWasEnabled = glIsEnabled(GL_FOG);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_TEXTURE_2D);
    glDisable(GL_FOG);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

    glColor4f((packedRgb & 0xFF) / 255.0f,
              ((packedRgb >> 8) & 0xFF) / 255.0f,
              ((packedRgb >> 16) & 0xFF) / 255.0f,
              alpha / 255.0f);
    glBegin(GL_QUADS);
    glVertex2f(0.0f, 0.0f);
    glVertex2f(1.0f, 0.0f);
    glVertex2f(1.0f, 1.0f);
    glVertex2f(0.0f, 1.0f);
    glEnd();
    glColor4f(1.0f, 1.0f, 1.0f, 1.0f);

    if (fogWasEnabled == GL_TRUE)
    {
      glEnable(GL_FOG);
    }
    if (textureWasEnabled == GL_TRUE)
    {
      glEnable(GL_TEXTURE_2D);
    }
    if (depthWasEnabled == GL_TRUE)
    {
      glEnable(GL_DEPTH_TEST);
    }
    glScissor(previousScissor[0], previousScissor[1], previousScissor[2], previousScissor[3]);
    if (scissorWasEnabled != GL_TRUE)
    {
      glDisable(GL_SCISSOR_TEST);
    }

    glMatrixMode(GL_MODELVIEW);
    glPopMatrix();
    glMatrixMode(GL_PROJECTION);
    glPopMatrix();
    glMatrixMode(GL_MODELVIEW);
  }

  void MapViewer::drawGameViewHudQuads(const std::vector<orphen::ported::render::HudQuad> &quads,
                                       int framebufferWidth,
                                       int framebufferHeight) const
  {
    if (quads.empty() || framebufferWidth <= 0 || framebufferHeight <= 0)
    {
      return;
    }
    const ViewportRect gameView = gameViewportRect(framebufferWidth, framebufferHeight);

    GLint previousViewport[4] = {0, 0, 0, 0};
    glGetIntegerv(GL_VIEWPORT, previousViewport);
    GLint previousScissor[4] = {0, 0, 0, 0};
    glGetIntegerv(GL_SCISSOR_BOX, previousScissor);
    const GLboolean scissorWasEnabled = glIsEnabled(GL_SCISSOR_TEST);
    const GLboolean cullWasEnabled = glIsEnabled(GL_CULL_FACE);
    const GLboolean blendWasEnabled = glIsEnabled(GL_BLEND);
    const GLboolean textureWasEnabled = glIsEnabled(GL_TEXTURE_2D);
    GLint previousBlendSrc = GL_ONE;
    GLint previousBlendDst = GL_ZERO;
    glGetIntegerv(GL_BLEND_SRC, &previousBlendSrc);
    glGetIntegerv(GL_BLEND_DST, &previousBlendDst);

    // The GS scissor is the 640x224 field; a sprite reaching past its edge
    // (the sun near a screen corner) stops there rather than in the bars.
    glViewport(0, 0, framebufferWidth, framebufferHeight);
    glEnable(GL_SCISSOR_TEST);
    glScissor(gameView.x, gameView.y, gameView.width, gameView.height);
    // drawHudQuads' ortho is y-down, which turns its fans back-facing.
    glDisable(GL_CULL_FACE);

    drawHudQuads(quads, framebufferWidth, framebufferHeight);

    glColor4f(1.0f, 1.0f, 1.0f, 1.0f);
    glBlendFunc(static_cast<GLenum>(previousBlendSrc), static_cast<GLenum>(previousBlendDst));
    if (blendWasEnabled == GL_TRUE)
    {
      glEnable(GL_BLEND);
    }
    if (textureWasEnabled == GL_TRUE)
    {
      glEnable(GL_TEXTURE_2D);
    }
    if (cullWasEnabled == GL_TRUE)
    {
      glEnable(GL_CULL_FACE);
    }
    glScissor(previousScissor[0], previousScissor[1], previousScissor[2], previousScissor[3]);
    if (scissorWasEnabled != GL_TRUE)
    {
      glDisable(GL_SCISSOR_TEST);
    }
    glViewport(previousViewport[0], previousViewport[1], previousViewport[2], previousViewport[3]);
  }

  void MapViewer::sampleLensFlare(const ViewportRect &gameView) const
  {
    if (!lensFlareSampleRect_.has_value() || gameView.width <= 0 || gameView.height <= 0)
    {
      return;
    }
    using orphen::ported::render::LensFlareSampleRect;
    const LensFlareSampleRect &rect = *lensFlareSampleRect_;

    // The block in the 640x224 field, scaled into the game's picture and
    // flipped into GL's bottom-up rows. At 640x448 that is 8x8 pixels for the
    // original's 8x4; the original sums 32 pixels, so the sum below is the mean
    // over however many this covers, times 32.
    const auto toWindowX = [&](int fieldX) {
      return gameView.x + (fieldX * gameView.width) / 640;
    };
    const auto toWindowRowFromTop = [&](int fieldY) {
      return (fieldY * gameView.height) / 224;
    };
    int left = toWindowX(rect.x);
    int right = toWindowX(rect.x + LensFlareSampleRect::kWidth);
    const int topFromTop = toWindowRowFromTop(rect.y);
    const int bottomFromTop = toWindowRowFromTop(rect.y + LensFlareSampleRect::kHeight);
    int bottom = gameView.y + gameView.height - bottomFromTop;
    int top = gameView.y + gameView.height - topFromTop;
    left = std::max(left, gameView.x);
    right = std::min(right, gameView.x + gameView.width);
    bottom = std::max(bottom, gameView.y);
    top = std::min(top, gameView.y + gameView.height);
    const int width = std::max(1, right - left);
    const int height = std::max(1, top - bottom);

    std::vector<std::uint8_t> pixels(static_cast<std::size_t>(width) * height * 4u);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(left, bottom, width, height, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());

    std::uint64_t channelSum = 0;
    for (std::size_t pixel = 0; pixel < pixels.size(); pixel += 4)
    {
      channelSum += static_cast<std::uint64_t>(pixels[pixel]) + pixels[pixel + 1] + pixels[pixel + 2];
    }
    const std::uint64_t pixelCount = static_cast<std::uint64_t>(width) * height;
    const std::uint64_t originalPixels =
        static_cast<std::uint64_t>(LensFlareSampleRect::kWidth) * LensFlareSampleRect::kHeight;
    lensFlareSample_ = static_cast<int>((channelSum * originalPixels) / pixelCount);
  }

  void MapViewer::drawHudQuads(const std::vector<orphen::ported::render::HudQuad> &quads,
                               int framebufferWidth,
                               int framebufferHeight) const
  {
    if (quads.empty() || textureSlots_ == nullptr || framebufferWidth <= 0 ||
        framebufferHeight <= 0)
    {
      return;
    }

    const ScreenFit fit = originalScreenFit(framebufferWidth, framebufferHeight);

    glMatrixMode(GL_PROJECTION);
    glPushMatrix();
    glLoadIdentity();
    glOrtho(0.0, static_cast<double>(framebufferWidth), static_cast<double>(framebufferHeight), 0.0,
            -1.0, 1.0);
    glMatrixMode(GL_MODELVIEW);
    glPushMatrix();
    glLoadIdentity();

    const GLboolean depthWasEnabled = glIsEnabled(GL_DEPTH_TEST);
    const GLboolean fogWasEnabled = glIsEnabled(GL_FOG);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_FOG);
    glEnable(GL_TEXTURE_2D);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    glEnable(GL_BLEND);

    unsigned int boundTexture = 0;
    int boundBlend = -1;
    for (const auto &quad : quads)
    {
      const unsigned int textureId =
          quad.clutBank >= 0
              ? clutBankTexture(quad.textureSlot, quad.clutBank)
              : (static_cast<std::size_t>(quad.textureSlot) < slotTextureIds_.size()
                     ? slotTextureIds_[static_cast<std::size_t>(quad.textureSlot)]
                     : 0u);
      if (textureId == 0)
      {
        continue;
      }
      const auto &texture = textureSlots_->slot(static_cast<std::size_t>(quad.textureSlot)).texture;
      if (texture.width == 0 || texture.height == 0)
      {
        continue;
      }
      if (textureId != boundTexture)
      {
        boundTexture = textureId;
        glBindTexture(GL_TEXTURE_2D, boundTexture);
      }
      if (quad.blendMode != boundBlend)
      {
        boundBlend = quad.blendMode;
        // FUN_00207de8's ladder. Mode 2 is the additive one; 1 and 3 both
        // resolve to ordinary source-alpha blending on this path, and 0 leaves
        // ABE off, so the quad replaces what is under it.
        if (boundBlend == 2)
        {
          glBlendFunc(GL_SRC_ALPHA, GL_ONE);
        }
        else if (boundBlend == 0)
        {
          glBlendFunc(GL_ONE, GL_ZERO);
        }
        else
        {
          glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        }
      }

      // FUN_00207DE8:130-141, the fold every packet's RGBAQ goes through on
      // the way to the GS. An *untextured* packet keeps its rgb and halves
      // only the alpha; a textured one halves all four channels:
      //
      //   uVar8 = (uVar8 & 0xfefefefe) >> 1;
      //
      // A HudQuad always names a sheet, so it always takes the second branch,
      // and FUN_0022EB00's two colours reach the GS as 0x7F7F7F7F and
      // 0x207F7F7F -- 0x80 being 1.0, that is a lit pip at 0.99 and a dark one
      // at **0.25**, not the 0.5 the authored 0x40 reads as. Skipping the fold
      // drew every dark pip at twice its alpha, which is most of why the
      // pentagon's rings ran together.
      const std::uint32_t packed =
          quad.textureSlot >= 0 ? ((quad.color & 0xFEFEFEFEu) >> 1)
                                : ((quad.color & 0x00FFFFFFu) | ((quad.color & 0xFE000000u) >> 1));
      const float scale = 1.0f / 128.0f;
      glColor4f(static_cast<float>(packed & 0xFF) * scale,
                static_cast<float>((packed >> 8) & 0xFF) * scale,
                static_cast<float>((packed >> 16) & 0xFF) * scale,
                static_cast<float>((packed >> 24) & 0xFF) * scale);

      // The packet is a four-vertex triangle fan; a quad draws the same shape.
      glBegin(GL_TRIANGLE_FAN);
      for (int corner = 0; corner < 4; ++corner)
      {
        glTexCoord2f(quad.u[corner] / texture.width, quad.v[corner] / texture.height);
        glVertex2f(fit.offsetX + quad.x[corner] * fit.scaleX,
                   fit.offsetY + quad.y[corner] * fit.scaleY);
      }
      glEnd();
    }

    glBindTexture(GL_TEXTURE_2D, 0);
    glDisable(GL_BLEND);
    glDisable(GL_TEXTURE_2D);
    if (fogWasEnabled == GL_TRUE)
    {
      glEnable(GL_FOG);
    }
    if (depthWasEnabled == GL_TRUE)
    {
      glEnable(GL_DEPTH_TEST);
    }
    glMatrixMode(GL_MODELVIEW);
    glPopMatrix();
    glMatrixMode(GL_PROJECTION);
    glPopMatrix();
    glMatrixMode(GL_MODELVIEW);
  }

  void MapViewer::drawDialogueSprites(int framebufferWidth,
                                      int framebufferHeight,
                                      int firstBucket,
                                      int lastBucket) const
  {
    if (textureSlots_ == nullptr || framebufferWidth <= 0 || framebufferHeight <= 0)
    {
      return;
    }

    // The same fit the bars and the ported debug overlay use, so the 0x1E
    // FUN_00238a08 lifts a cutscene line by lands where the bar edge is.
    const ScreenFit fit = originalScreenFit(framebufferWidth, framebufferHeight);
    const float offsetX = fit.offsetX;
    const float offsetY = fit.offsetY;

    glMatrixMode(GL_PROJECTION);
    glPushMatrix();
    glLoadIdentity();
    glOrtho(0.0, static_cast<double>(framebufferWidth), static_cast<double>(framebufferHeight), 0.0, -1.0, 1.0);
    glMatrixMode(GL_MODELVIEW);
    glPushMatrix();
    glLoadIdentity();

    const GLboolean depthWasEnabled = glIsEnabled(GL_DEPTH_TEST);
    const GLboolean fogWasEnabled = glIsEnabled(GL_FOG);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_FOG);
    glEnable(GL_TEXTURE_2D);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

    // The entry colour at +0x30 goes straight into RGBAQ, where 0x80 is x1.0
    // through the GS's (Ct * Cv) >> 7. Most entries carry 0x80808080, plain
    // white; the speaker's name is 0x80606000.
    const auto submitColor = [](std::uint32_t packed) {
      const float scale = 1.0f / 128.0f;
      glColor4f(static_cast<float>(packed & 0xFF) * scale,
                static_cast<float>((packed >> 8) & 0xFF) * scale,
                static_cast<float>((packed >> 16) & 0xFF) * scale,
                static_cast<float>((packed >> 24) & 0xFF) * scale);
    };

    unsigned int boundTexture = 0;
    std::uint32_t submittedColor = 0;
    // FUN_00207938 sets PRIM.ABE from the entry's +0x2C. The list is almost all
    // glyphs, which carry 1, so blending starts on and only a blend-mode-0
    // entry -- the field menu's bar -- turns it off.
    int submittedBlendMode = 1;
    // The GS's TEST register discards alpha-0 texels outright (ATST GREATER,
    // AREF 0), blended or not. That is what keeps the transparent corners of
    // a blend-mode-0 entry -- the Equip screen's button glyphs -- off the
    // screen; blended ones lose nothing to it.
    glEnable(GL_ALPHA_TEST);
    glAlphaFunc(GL_GREATER, 0.0f);
    for (const auto &sprite : dialogueSprites_)
    {
      if (sprite.sortBucket < firstBucket || sprite.sortBucket > lastBucket)
      {
        continue;
      }
      const auto slot = static_cast<std::size_t>(sprite.textureSlot);
      if (slot >= slotTextureIds_.size() || slotTextureIds_[slot] == 0)
      {
        ++dialogueDrawTally_.noSlotTexture;
        continue;
      }
      const auto &texture = textureSlots_->slot(slot).texture;
      if (texture.width == 0 || texture.height == 0)
      {
        ++dialogueDrawTally_.emptyTexture;
        continue;
      }

      // FUN_00207938 splits its texture argument into a slot and a 4-bit CLUT
      // window; the prompt, the choice cursor and the button icons all live on
      // the same PSMT4 sheets as other sprites and are told apart only by the
      // bank. A sprite that asks for one gets the banked page, the rest keep
      // the plain 8-bit read.
      const unsigned int spriteTexture =
          sprite.clutBank >= 0 ? clutBankTexture(sprite.textureSlot, sprite.clutBank)
                               : slotTextureIds_[slot];
      if (spriteTexture == 0)
      {
        ++dialogueDrawTally_.noBankTexture;
        continue;
      }

      if (spriteTexture != boundTexture)
      {
        boundTexture = spriteTexture;
        glBindTexture(GL_TEXTURE_2D, boundTexture);
      }
      if (sprite.color != submittedColor)
      {
        submittedColor = sprite.color;
        submitColor(submittedColor);
      }
      if (sprite.blendMode != submittedBlendMode)
      {
        submittedBlendMode = sprite.blendMode;
        if (submittedBlendMode == 0)
        {
          glDisable(GL_BLEND);
        }
        else
        {
          glEnable(GL_BLEND);
        }
      }

      const float u0 = static_cast<float>(sprite.u) / texture.width;
      const float u1 = static_cast<float>(sprite.u + sprite.sourceWidth) / texture.width;
      const float v0 = static_cast<float>(sprite.v) / texture.height;
      const float v1 = static_cast<float>(sprite.v + sprite.sourceHeight) / texture.height;

      const float left = offsetX + sprite.x * fit.scaleX;
      const float top = offsetY + sprite.y * fit.scaleY;
      const float right = left + sprite.width * fit.scaleX;
      const float bottom = top + sprite.height * fit.scaleY;
      if (right - left < 0.5f || bottom - top < 0.5f)
      {
        // Sub-pixel: the quad is submitted but rasterises to nothing.
        ++dialogueDrawTally_.degenerate;
      }
      ++dialogueDrawTally_.submitted;

      glBegin(GL_QUADS);
      glTexCoord2f(u0, v0);
      glVertex2f(left, top);
      glTexCoord2f(u1, v0);
      glVertex2f(right, top);
      glTexCoord2f(u1, v1);
      glVertex2f(right, bottom);
      glTexCoord2f(u0, v1);
      glVertex2f(left, bottom);
      glEnd();
    }

    glBindTexture(GL_TEXTURE_2D, 0);
    glDisable(GL_ALPHA_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_TEXTURE_2D);
    if (fogWasEnabled == GL_TRUE)
    {
      glEnable(GL_FOG);
    }
    if (depthWasEnabled == GL_TRUE)
    {
      glEnable(GL_DEPTH_TEST);
    }

    glMatrixMode(GL_MODELVIEW);
    glPopMatrix();
    glMatrixMode(GL_PROJECTION);
    glPopMatrix();
    glMatrixMode(GL_MODELVIEW);
  }

  void MapViewer::setOriginalDebugGlyphs(std::vector<orphen::ported::debug::DebugGlyph> glyphs)
  {
    originalDebugGlyphs_ = std::move(glyphs);
  }

  orphen::ported::psm2::Vec3 MapViewer::freeViewerMovement(float strafe, float forward) const
  {
    const auto basis = viewerGroundBasis(cameraYawDegrees_);
    const float viewerX = basis.right.x * strafe + basis.forward.x * forward;
    const float viewerZ = basis.right.z * strafe + basis.forward.z * forward;
    return {viewerX, -viewerZ, 0.0f};
  }

  void MapViewer::printLoadedSceneTree(std::ostream &output) const
  {
    if (!sceneResources_.has_value())
    {
      output << "[scene-tree] unavailable for " << loadedSourceDescription_ << '\n';
      return;
    }

    printSceneResourceTree(buildSceneResourceTree(*sceneResources_), output);
  }

  std::size_t MapViewer::dumpSceneResources(const std::filesystem::path &directory) const
  {
    if (!sceneResources_.has_value())
    {
      return 0;
    }
    std::error_code error;
    std::filesystem::create_directories(directory, error);
    std::size_t written = 0;
    for (const SceneResourceRecord &record : sceneResources_->records())
    {
      std::ostringstream name;
      name << "cat" << std::setw(2) << std::setfill('0') << record.category << "_id"
           << std::hex << std::setw(4) << std::setfill('0') << record.resourceId << ".bin";
      const std::vector<std::uint8_t> decoded = sceneResources_->decodeRecord(record);
      std::ofstream file(directory / name.str(), std::ios::binary);
      if (!file)
      {
        continue;
      }
      file.write(reinterpret_cast<const char *>(decoded.data()),
                 static_cast<std::streamsize>(decoded.size()));
      ++written;
    }
    return written;
  }

  void MapViewer::setTexturePages(std::vector<LoadedDiscTexturePage> texturePages)
  {
    releaseUploadedTextures();
    texturePages_ = std::move(texturePages);
    textureUploadDirty_ = true;
    mapSlotPages_ = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9};
  }

  void MapViewer::setMapTextureSlotPages(const std::array<int, kMapTextureSlotCount> &pageForSlot)
  {
    mapSlotPages_ = pageForSlot;
  }

  // A slot the table leaves at zero is not loaded by FUN_0022A178, so it keeps
  // whatever the previous scene put there. The global slot cache holds exactly
  // that, so it answers for those slots.
  const std::vector<unsigned int> &MapViewer::mapSlotTextureIds() const
  {
    ensureTexturesUploaded();
    ensureSlotTexturesUploaded();
    mapSlotTextureIds_.assign(kMapTextureSlotCount, 0);
    for (std::size_t slot = 0; slot < kMapTextureSlotCount; ++slot)
    {
      const int page = mapSlotPages_[slot];
      if (page >= 0)
      {
        if (static_cast<std::size_t>(page) < uploadedTextureIds_.size())
        {
          mapSlotTextureIds_[slot] = uploadedTextureIds_[static_cast<std::size_t>(page)];
        }
      }
      else if (slot < slotTextureIds_.size())
      {
        mapSlotTextureIds_[slot] = slotTextureIds_[slot];
      }
    }
    return mapSlotTextureIds_;
  }

  std::size_t MapViewer::dumpTexturePages(const std::filesystem::path &directory) const
  {
    std::error_code error;
    std::filesystem::create_directories(directory, error);

    std::size_t written = 0;
    for (std::size_t pageIndex = 0; pageIndex < texturePages_.size(); ++pageIndex)
    {
      const auto &page = texturePages_[pageIndex];
      const auto &texture = page.texture;
      if (texture.rgbaPixels.empty())
      {
        continue;
      }

      std::filesystem::path path =
          directory / ("page" + std::to_string(pageIndex) + "_tex_" + page.resourceIdHex + ".pam");
      std::ofstream output(path, std::ios::binary);
      if (!output)
      {
        continue;
      }
      output << "P7\nWIDTH " << texture.width << "\nHEIGHT " << texture.height
             << "\nDEPTH 4\nMAXVAL 255\nTUPLTYPE RGB_ALPHA\nENDHDR\n";
      output.write(reinterpret_cast<const char *>(texture.rgbaPixels.data()),
                   static_cast<std::streamsize>(texture.rgbaPixels.size()));
      if (output.good())
      {
        ++written;
        std::cout << "[textures] page " << pageIndex << " tex_" << page.resourceIdHex << " "
                  << texture.width << "x" << texture.height << " -> " << path.string() << '\n';
      }
    }

    // The entity side of the same question. Map pages are indexed by a material
    // slot's type byte; entity models go through the resident slot cache
    // instead, so a texture can be present in one and absent from the other.
    if (textureSlots_ != nullptr)
    {
      for (std::size_t slot = 0; slot < orphen::ported::resource::kTextureSlotCount; ++slot)
      {
        const auto &state = textureSlots_->slot(slot);
        if (state.texture.rgbaPixels.empty())
        {
          continue;
        }
        std::ostringstream name;
        name << "slot" << std::setw(2) << std::setfill('0') << slot << "_tex_" << std::hex
             << std::setw(4) << std::setfill('0') << state.DAT_003429a8_residentId << ".pam";
        std::filesystem::path path = directory / name.str();
        std::ofstream output(path, std::ios::binary);
        if (!output)
        {
          continue;
        }
        output << "P7\nWIDTH " << state.texture.width << "\nHEIGHT " << state.texture.height
               << "\nDEPTH 4\nMAXVAL 255\nTUPLTYPE RGB_ALPHA\nENDHDR\n";
        output.write(reinterpret_cast<const char *>(state.texture.rgbaPixels.data()),
                     static_cast<std::streamsize>(state.texture.rgbaPixels.size()));
        if (output.good())
        {
          ++written;
          std::cout << "[textures] slot " << slot << " " << name.str() << '\n';
        }
      }
    }
    return written;
  }

  void MapViewer::releaseSlotTextures() const
  {
    if (!slotTextureIds_.empty())
    {
      glDeleteTextures(static_cast<GLsizei>(slotTextureIds_.size()), slotTextureIds_.data());
      slotTextureIds_.clear();
    }
    // The bank views are the same sheets read 4-bit, so they go stale together.
    for (const auto &entry : clutBankTextureIds_)
    {
      const GLuint id = entry.second;
      glDeleteTextures(1, &id);
    }
    clutBankTextureIds_.clear();
  }

  void MapViewer::releaseUploadedTextures() const
  {
    if (!uploadedTextureIds_.empty())
    {
      glDeleteTextures(static_cast<GLsizei>(uploadedTextureIds_.size()), uploadedTextureIds_.data());
      uploadedTextureIds_.clear();
    }
    textureUploadDirty_ = true;
  }

  // Deliberately no "same pointer, nothing to do" shortcut. This is called
  // every simulation step with the address of a cache that lives inside
  // EntityModelStore, so the pointer is the same forever -- including across a
  // scene reload, which resets the cache and refills every slot in place. The
  // upload keys on the cache's generation instead; see
  // ensureSlotTexturesUploaded.
  void MapViewer::setTextureSlotCache(const orphen::ported::resource::TextureSlotCache *slots)
  {
    textureSlots_ = slots;
  }

  // One GL texture per occupied cache slot. This is where the port stops
  // following FUN_00210368 / FUN_002103d0, which move the decoded pixels into GS
  // VRAM through a BITBLT packet: a texture object is the GL equivalent and the
  // slot index stays the same currency the subdraw records use.
  void MapViewer::ensureSlotTexturesUploaded() const
  {
    const std::uint64_t cacheGeneration = textureSlots_ != nullptr ? textureSlots_->generation() : 0;
    if (!slotTextureUploadDirty_ && cacheGeneration == uploadedSlotGeneration_)
    {
      return;
    }
    slotTextureUploadDirty_ = false;
    uploadedSlotGeneration_ = cacheGeneration;

    releaseSlotTextures();
    if (textureSlots_ == nullptr)
    {
      return;
    }

    slotTextureIds_.assign(orphen::ported::resource::kTextureSlotCount, 0);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    for (std::size_t slot = 0; slot < orphen::ported::resource::kTextureSlotCount; ++slot)
    {
      const auto &state = textureSlots_->slot(slot);
      if (state.texture.rgbaPixels.empty())
      {
        continue;
      }
      GLuint textureId = 0;
      glGenTextures(1, &textureId);
      glBindTexture(GL_TEXTURE_2D, textureId);
      // TEX1_1 is `0x60` in the s01_e012 GS dump -- MMAG 1, MMIN 1, both
      // LINEAR -- and it is written 160 times across the capture without ever
      // taking another value. MXL and LCM are 0, so there are no mipmaps and
      // the minification filter is plain bilinear too, which is what GL_LINEAR
      // with no mipmap levels gives. The GS filters the RGBA the CLUT lookup
      // produced, so filtering an already-expanded RGBA8 page is the same
      // operation. SCISSOR_1 is 640x224, one interlaced field, so every sheet
      // is magnified several times over and this is not a subtle difference:
      // GL_NEAREST turned the graded alpha ramp on Sephy's hair sheet into hard
      // strand edges.
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
      // REPEAT, not clamp: a UV animation track scrolls its offset across a
      // whole 256-texel page and relies on wrapping round. CLAMP_1 is 0 in the
      // same dump, WMS and WMT both REPEAT, so this is what the GS does.
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
      glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, state.texture.width, state.texture.height, 0,
                   GL_RGBA, GL_UNSIGNED_BYTE, state.texture.rgbaPixels.data());
      slotTextureIds_[slot] = textureId;
    }
    glBindTexture(GL_TEXTURE_2D, 0);
  }

  void MapViewer::ensureTexturesUploaded() const
  {
    if (!textureUploadDirty_)
    {
      return;
    }

    uploadedTextureIds_.assign(texturePages_.size(), 0);
    if (texturePages_.empty())
    {
      textureUploadDirty_ = false;
      return;
    }

    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    for (std::size_t pageIndex = 0; pageIndex < texturePages_.size(); ++pageIndex)
    {
      GLuint textureId = 0;
      glGenTextures(1, &textureId);
      glBindTexture(GL_TEXTURE_2D, textureId);
      // TEX1_1 is `0x60` in the s01_e012 GS dump -- MMAG 1, MMIN 1, both
      // LINEAR -- and it is written 160 times across the capture without ever
      // taking another value. MXL and LCM are 0, so there are no mipmaps and
      // the minification filter is plain bilinear too, which is what GL_LINEAR
      // with no mipmap levels gives. The GS filters the RGBA the CLUT lookup
      // produced, so filtering an already-expanded RGBA8 page is the same
      // operation. SCISSOR_1 is 640x224, one interlaced field, so every sheet
      // is magnified several times over and this is not a subtle difference:
      // GL_NEAREST turned the graded alpha ramp on Sephy's hair sheet into hard
      // strand edges.
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
      // REPEAT, not clamp: a UV animation track scrolls its offset across a
      // whole 256-texel page and relies on wrapping round. CLAMP_1 is 0 in the
      // same dump, WMS and WMT both REPEAT, so this is what the GS does.
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);

      const auto &texture = texturePages_[pageIndex].texture;
      glTexImage2D(GL_TEXTURE_2D,
                   0,
                   GL_RGBA,
                   texture.width,
                   texture.height,
                   0,
                   GL_RGBA,
                   GL_UNSIGNED_BYTE,
                   texture.rgbaPixels.data());
      uploadedTextureIds_[pageIndex] = textureId;
    }
    glBindTexture(GL_TEXTURE_2D, 0);
    textureUploadDirty_ = false;
  }

  void MapViewer::resetCamera()
  {
    if (map_.has_value() && map_->bounds.valid)
    {
      cameraTarget_ = toViewerSpace(boundsCenter(map_->bounds));
      cameraDistance_ = boundsRadius(map_->bounds);
    }
    else
    {
      cameraTarget_ = {};
      cameraDistance_ = 12.0f;
    }

    cameraYawDegrees_ = 35.0f;
    cameraPitchDegrees_ = -55.0f;
    followCameraPose_ = {};
  }

  // The 4:3 box the game's picture occupies inside the window, and the bars
  // around it. render() sets the 3D viewport to this and the fade quad covers
  // exactly the same rectangle -- FUN_0025d0e0's sprite is drawn in GS screen
  // space, so it covers the picture and nothing else. Letting it cover the
  // whole window whited out the bars too, which the original has no way to do.
  MapViewer::ViewportRect MapViewer::gameViewportRect(int framebufferWidth, int framebufferHeight)
  {
    const float aspect = orphen::ported::render::constants::kDisplayAspect;
    int width = framebufferWidth;
    int height = static_cast<int>(static_cast<float>(framebufferWidth) / aspect + 0.5f);
    if (height > framebufferHeight)
    {
      height = framebufferHeight;
      width = static_cast<int>(static_cast<float>(framebufferHeight) * aspect + 0.5f);
    }
    return {(framebufferWidth - width) / 2, (framebufferHeight - height) / 2, width, height};
  }

  // Copies the game's picture out of the back buffer into the bottom-left corner
  // of `texture`, making it or growing it to the next power of two as needed.
  void MapViewer::copyGameView(const ViewportRect &gameView,
                               unsigned int &texture,
                               int &textureWidth,
                               int &textureHeight)
  {
    const auto nextPowerOfTwo = [](int value) {
      int result = 1;
      while (result < value)
      {
        result <<= 1;
      }
      return result;
    };
    const int wantWidth = nextPowerOfTwo(gameView.width);
    const int wantHeight = nextPowerOfTwo(gameView.height);

    if (texture == 0)
    {
      GLuint created = 0;
      glGenTextures(1, &created);
      texture = created;
      textureWidth = 0;
      textureHeight = 0;
    }

    glBindTexture(GL_TEXTURE_2D, texture);
    if (wantWidth != textureWidth || wantHeight != textureHeight)
    {
      // RGBA, not RGB. The back buffer is RGBA8, and a three-channel target
      // makes glCopyTexSubImage2D convert every pixel on the way in. Measured
      // on s01_e024 at 1280x960, --render-bench 8: 4.0 ms a render with no
      // capture at all, 4.4 ms with this, 5.15 ms with GL_RGB.
      glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, wantWidth, wantHeight, 0, GL_RGBA,
                   GL_UNSIGNED_BYTE, nullptr);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
      // The smear's transformed quad can reach past the source rectangle. TEX0's CLAMP
      // is cleared to REPEAT by FUN_00201a38, but the original's texture *is*
      // the framebuffer and its wrap lands on the neighbouring page rather than
      // on the opposite edge of the picture; clamping is the closer of the two
      // wrong answers, and it is what a zoom-in never reaches anyway.
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
      textureWidth = wantWidth;
      textureHeight = wantHeight;
    }

    glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, gameView.x, gameView.y, gameView.width,
                        gameView.height);
    glBindTexture(GL_TEXTURE_2D, 0);
  }

  // The source half of FUN_00201a38: keep a copy of the frame the player is
  // looking at, so the next one can blend it back in.
  //
  // The original gets this for free -- it names the other framebuffer in TEX0
  // and the GS reads it in place. There is no equivalent here, so the game's
  // picture is copied out of the back buffer once per presented frame.
  //
  void MapViewer::captureFrameFeedbackSource(const ViewportRect &gameView) const
  {
    // Not gated on screenSmearDisabled_ any more. --no-screen-smear suppresses
    // the smear *quad*; the copy itself is also what a framebuffer material
    // slot samples, and the console has the other buffer sitting there whether
    // or not FUN_00201A38 is drawing. Measured cost is 0.4 ms at 1280x960.
    if (gameView.width <= 0 || gameView.height <= 0)
    {
      return;
    }

    copyGameView(gameView, frameFeedbackTexture_, frameFeedbackTextureWidth_, frameFeedbackTextureHeight_);
    frameFeedbackCapturedWidth_ = gameView.width;
    frameFeedbackCapturedHeight_ = gameView.height;
  }

  // The draw half. One alpha-blended textured quad over the game's picture,
  // with the vertex positions FUN_00201a38 computed and the source rectangle it
  // never moves.
  void MapViewer::drawFrameFeedbackQuad(const ViewportRect &gameView) const
  {
    if (screenSmearDisabled_ || !frameFeedbackQuad_.has_value() || frameFeedbackTexture_ == 0 ||
        frameFeedbackCapturedWidth_ <= 0 || frameFeedbackCapturedHeight_ <= 0 ||
        gameView.width <= 0 || gameView.height <= 0)
    {
      return;
    }

    const orphen::ported::render::FeedbackQuad &quad = *frameFeedbackQuad_;

    // The quad's UVs are in the original's 640x224 frame and the capture is the
    // whole of that frame, so the first step is a plain ratio. The second is
    // the used fraction of the power-of-two texture.
    //
    // v flips. GS v counts down from the top row; a texture copied out of the
    // back buffer has its origin at the bottom.
    const float usedU = static_cast<float>(frameFeedbackCapturedWidth_) /
                        static_cast<float>(frameFeedbackTextureWidth_);
    const float usedV = static_cast<float>(frameFeedbackCapturedHeight_) /
                        static_cast<float>(frameFeedbackTextureHeight_);
    const auto textureU = [usedU](float u) {
      return (u / orphen::ported::render::kFeedbackScreenWidth) * usedU;
    };
    const auto textureV = [usedV](float v) {
      return (1.0f - v / orphen::ported::render::kFeedbackScreenHeight) * usedV;
    };

    // Scissored to the game's picture for the reason the fade quad is: a
    // rotated or zoomed-out quad would otherwise spill the picture onto the
    // letterbox bars, which are outside the frame the GS sprite lives in.
    const GLboolean scissorWasEnabled = glIsEnabled(GL_SCISSOR_TEST);
    GLint previousScissor[4] = {0, 0, 0, 0};
    glGetIntegerv(GL_SCISSOR_BOX, previousScissor);
    glEnable(GL_SCISSOR_TEST);
    glScissor(gameView.x, gameView.y, gameView.width, gameView.height);

    GLint previousViewport[4] = {0, 0, 0, 0};
    glGetIntegerv(GL_VIEWPORT, previousViewport);
    glViewport(gameView.x, gameView.y, gameView.width, gameView.height);

    glMatrixMode(GL_PROJECTION);
    glPushMatrix();
    glLoadIdentity();
    // Straight into the original's own units: x across 640, y down 224.
    glOrtho(0.0, orphen::ported::render::kFeedbackScreenWidth,
            orphen::ported::render::kFeedbackScreenHeight, 0.0, -1.0, 1.0);
    glMatrixMode(GL_MODELVIEW);
    glPushMatrix();
    glLoadIdentity();

    const GLboolean depthWasEnabled = glIsEnabled(GL_DEPTH_TEST);
    const GLboolean fogWasEnabled = glIsEnabled(GL_FOG);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_FOG);
    glEnable(GL_TEXTURE_2D);
    glEnable(GL_BLEND);
    // ALPHA_1 = 0x44 is (Cs - Cd) * As + Cd, which is this.
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    glBindTexture(GL_TEXTURE_2D, frameFeedbackTexture_);

    // RGBAQ is `alpha << 24 | 0x808080` under MODULATE, and 0x80 is unity on
    // the GS -- so the colour is the texture's own and only alpha does work.
    glColor4f(1.0f, 1.0f, 1.0f, quad.blendFactor);
    glBegin(GL_TRIANGLE_FAN);
    for (const auto &vertex : quad.vertices)
    {
      glTexCoord2f(textureU(vertex.u), textureV(vertex.v));
      glVertex2f(vertex.x, vertex.y);
    }
    glEnd();
    glColor4f(1.0f, 1.0f, 1.0f, 1.0f);

    glBindTexture(GL_TEXTURE_2D, 0);
    glDisable(GL_TEXTURE_2D);
    if (fogWasEnabled == GL_TRUE)
    {
      glEnable(GL_FOG);
    }
    if (depthWasEnabled == GL_TRUE)
    {
      glEnable(GL_DEPTH_TEST);
    }

    glViewport(previousViewport[0], previousViewport[1], previousViewport[2], previousViewport[3]);
    glScissor(previousScissor[0], previousScissor[1], previousScissor[2], previousScissor[3]);
    if (scissorWasEnabled != GL_TRUE)
    {
      glDisable(GL_SCISSOR_TEST);
    }

    glMatrixMode(GL_MODELVIEW);
    glPopMatrix();
    glMatrixMode(GL_PROJECTION);
    glPopMatrix();
    glMatrixMode(GL_MODELVIEW);
  }

  namespace
  {
    constexpr const char *kDepthBlurVertexShader = R"(#version 120
void main()
{
  gl_Position = gl_ModelViewProjectionMatrix * gl_Vertex;
  gl_TexCoord[0] = gl_MultiTexCoord0;
}
)";

    // The GS's own arithmetic, in 0..255 levels: TEX1's bilinear filter across
    // and then down, and ALPHA 0x44 against the pixel already there. Each step
    // is a shift, so each one is floored.
    constexpr const char *kDepthBlurFragmentShader = R"(#version 120
uniform sampler2D picture;
uniform vec2 firstTexel;
uniform vec2 texelStep;
uniform vec2 weight;
uniform float alpha;
vec3 level(vec2 offset)
{
  return floor(texture2D(picture, gl_TexCoord[0].xy + offset).rgb * 255.0 + 0.5);
}
vec3 filterStep(vec3 from, vec3 to, float sixteenths)
{
  return from + floor((to - from) * sixteenths / 16.0);
}
void main()
{
  vec2 across = vec2(texelStep.x, 0.0);
  vec2 down = vec2(0.0, texelStep.y);
  vec3 upper = filterStep(level(firstTexel), level(firstTexel + across), weight.x);
  vec3 lower = filterStep(level(firstTexel + down), level(firstTexel + across + down), weight.x);
  vec3 source = filterStep(upper, lower, weight.y);
  vec3 here = level(vec2(0.0));
  gl_FragColor = vec4((here + floor((source - here) * alpha / 128.0)) / 255.0, 1.0);
}
)";
  } // namespace

  // One of FUN_002020A8's passes. The original names the buffer it is drawing
  // into as the texture; here the picture so far is copied out first.
  void MapViewer::drawDepthBlurPass(const orphen::ported::render::DepthBlurPass &pass,
                                    const ViewportRect &gameView) const
  {
    using orphen::ported::render::kFeedbackScreenHeight;
    using orphen::ported::render::kFeedbackScreenWidth;
    namespace gl = orphen::port::gl;
    if (gameView.width <= 0 || gameView.height <= 0)
    {
      return;
    }
    if (!depthBlurProgram_.has_value())
    {
      depthBlurProgram_ = gl::buildProgram(kDepthBlurVertexShader, kDepthBlurFragmentShader);
    }
    const unsigned int program = *depthBlurProgram_;
    if (program == 0)
    {
      return;
    }

    glPushAttrib(GL_ENABLE_BIT | GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_TEXTURE_BIT);
    copyGameView(gameView, depthBlurTexture_, depthBlurTextureWidth_, depthBlurTextureHeight_);

    glMatrixMode(GL_PROJECTION);
    glPushMatrix();
    glLoadIdentity();
    glOrtho(0.0, kFeedbackScreenWidth, kFeedbackScreenHeight, 0.0, -1.0, 1.0);
    glMatrixMode(GL_MODELVIEW);
    glPushMatrix();
    glLoadIdentity();

    glDisable(GL_CULL_FACE);
    glDisable(GL_ALPHA_TEST);
    // The shader does the blend.
    glDisable(GL_BLEND);
    // ZTST GEQUAL on a z that grows toward the camera, and ZMSK.
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LEQUAL);
    glDepthMask(GL_FALSE);
    glBindTexture(GL_TEXTURE_2D, depthBlurTexture_);

    // The copy fills the corner of its texture, bottom row first.
    const float usedU = static_cast<float>(gameView.width) / static_cast<float>(depthBlurTextureWidth_);
    const float usedV = static_cast<float>(gameView.height) / static_cast<float>(depthBlurTextureHeight_);
    const float texelU = usedU / kFeedbackScreenWidth;
    const float texelV = -usedV / kFeedbackScreenHeight;
    gl::useProgram(program);
    gl::setUniform(program, "firstTexel", static_cast<float>(pass.firstTexelX) * texelU,
                   static_cast<float>(pass.firstTexelY) * texelV);
    gl::setUniform(program, "texelStep", texelU, texelV);
    gl::setUniform(program, "weight", static_cast<float>(pass.weightX), static_cast<float>(pass.weightY));
    gl::setUniform(program, "alpha", static_cast<float>(pass.alpha));

    // Where the world's projection puts this depth. The ortho above negates z.
    const float depth = -(probeProjection_[10] * pass.viewDepth + probeProjection_[14]) / pass.viewDepth;
    const auto corner = [&](float x, float y) {
      glTexCoord2f(x * texelU, usedV + y * texelV);
      glVertex3f(x, y, depth);
    };
    glBegin(GL_TRIANGLE_FAN);
    corner(pass.left, pass.top);
    corner(pass.left, pass.bottom);
    corner(pass.right, pass.bottom);
    corner(pass.right, pass.top);
    glEnd();
    gl::useProgram(0);

    glPopMatrix();
    glMatrixMode(GL_PROJECTION);
    glPopMatrix();
    glMatrixMode(GL_MODELVIEW);
    glPopAttrib();
  }

  void MapViewer::update(float deltaSeconds, const orphen::port::InputSnapshot &input)
  {
    if (input.toggleDebugTextRequested)
    {
      originalDebugTextVisible_ = !originalDebugTextVisible_;
      std::cout << "[debug text] " << (originalDebugTextVisible_ ? "on" : "off") << '\n';
    }

    if (input.toggleDebugOverlayRequested)
    {
      debugOverlayVisible_ = !debugOverlayVisible_;
      std::cout << "[debug overlay] " << (debugOverlayVisible_ ? "on" : "off") << '\n';
    }

    // Uses last frame's matrices, which is what the click was aimed at anyway.
    // Not under the gallery: its matrices are the shelf's, not the scene's.
    if (input.probeRequested && !galleryActive_)
    {
      probeAt(input.probeX, input.probeY);
    }

    constexpr float kPanSpeed = 0.75f;
    constexpr float kYawSpeed = 70.0f;

    if (input.toggleWireframeRequested)
    {
      wireframe_ = !wireframe_;
    }

    if (input.previousMapRequested)
    {
      cycleDiscScene(-1);
    }
    if (input.nextMapRequested)
    {
      cycleDiscScene(1);
    }

    if (!leadPlayerView_.has_value())
    {
      // Yaw and pan only. The pitch and zoom controls this used to have were
      // bound to I/K and Q/E, which are not pad buttons and were only ever the
      // old map viewer's; `R` still resets the camera to its default framing.
      cameraYawDegrees_ += input.rotateX * kYawSpeed * deltaSeconds;
      const float panDistance = std::max(cameraDistance_, 10.0f) * kPanSpeed * deltaSeconds;
      const auto basis = viewerGroundBasis(cameraYawDegrees_);

      cameraTarget_.x += (basis.right.x * input.moveX + basis.forward.x * input.moveY) * panDistance;
      cameraTarget_.z += (basis.right.z * input.moveX + basis.forward.z * input.moveY) * panDistance;
    }
  }

  void MapViewer::updateFlyCamera(float deltaSeconds, const orphen::port::InputSnapshot &input)
  {
    if (input.toggleFlyCameraRequested)
    {
      flyCameraActive_ = !flyCameraActive_;
      // Every entry starts on the game camera, so the first frame of the fly
      // view is the game's picture widened to the window.
      if (flyCameraActive_)
      {
        snapFlyCameraToGame();
      }
      // The pose in --fly-camera's own form, so a view found by hand can be
      // photographed again.
      const auto &eye = flyCamera_.eye();
      constexpr double kDegreesPerRadian = 180.0 / kPi;
      std::cout << "[fly camera] " << (flyCameraActive_ ? "on" : "off") << " at --fly-camera "
                << std::fixed << std::setprecision(3) << eye.x << ',' << eye.y << ',' << eye.z << ','
                << flyCamera_.yawRadians() * kDegreesPerRadian << ','
                << flyCamera_.pitchRadians() * kDegreesPerRadian << std::defaultfloat << '\n';
    }
    if (!flyCameraActive_)
    {
      // F1 off leaves the gallery too; the runtime sees the request and
      // puts the scene back.
      if (galleryActive_)
      {
        runMenuCommand(MenuCommand::ToggleGallery);
      }
      return;
    }
    if (galleryActive_)
    {
      updateGallery(deltaSeconds, input);
      return;
    }
    if (input.flyCameraSnapRequested)
    {
      runMenuCommand(MenuCommand::SnapToGame);
    }
    if (input.toggleFlyCameraInsetRequested)
    {
      runMenuCommand(MenuCommand::ToggleInset);
    }
    if (input.toggleFlyCameraWholeMapRequested)
    {
      runMenuCommand(MenuCommand::ToggleWholeMap);
    }

    // The menu bar and its panels sit over everything else, so they see the
    // pointer first. Whatever they take -- the click, the hover -- the tree
    // and the world pick underneath do not also get.
    orphen::port::InputSnapshot underMenus = input;
    updateTextEntry(input);
    updateMenuBar(underMenus);
    updateEntityTree(underMenus);
    updateWorldPick(underMenus);
    orphen::port::InputSnapshot flyInput = input;
    if (input.pointerInWindow && harnessUiCovers(input.pointerX, input.pointerY))
    {
      // The wheel scrolled the tree, or was over a menu.
      flyInput.flySpeedSteps = 0;
    }
    flyCamera_.update(deltaSeconds, flyInput);
  }

  MenuBar MapViewer::menuBar() const
  {
    const auto item = [](const char *label, const char *shortcut, MenuCommand command) {
      return MenuItem{label, shortcut, command, false, false};
    };
    const auto check = [](const char *label, const char *shortcut, MenuCommand command, bool checked) {
      return MenuItem{label, shortcut, command, true, checked};
    };
    return MenuBar{
        Menu{"VIEW",
             {check("ENTITY TREE", "F5", MenuCommand::ToggleEntityTree, entityTreeVisible_),
              check("GAME VIEW INSET", "F4", MenuCommand::ToggleInset, flyCameraInset_),
              check("WHOLE MAP", "F3", MenuCommand::ToggleWholeMap, flyCameraWholeMap_),
              item("SNAP TO GAME CAMERA", "F2", MenuCommand::SnapToGame)}},
        Menu{"PLAYER",
             {check("PLAYER PARAMS", "", MenuCommand::TogglePlayerParams, playerParamsVisible_),
              check("SPELLS", "", MenuCommand::ToggleInventory, inventoryVisible_),
              check("ITEMS", "", MenuCommand::ToggleItems, itemsVisible_),
              item("HEAL", "0", MenuCommand::Heal), item("HIT: SCRATCH", "1", MenuCommand::HitScratch),
              item("HIT: HIT", "2", MenuCommand::HitHit), item("HIT: KNOCKBACK", "3", MenuCommand::HitKnockback),
              item("HIT: FLATTEN", "4", MenuCommand::HitFlatten), item("HIT: LETHAL", "5", MenuCommand::HitLethal)}},
        Menu{"SCENE", {check("MAP SELECT", "", MenuCommand::ToggleMapSelect, mapSelectVisible_),
                      item("STORY MAP", "F6", MenuCommand::OpenStoryMap)}},
        Menu{"GALLERY", {check("OBJECT GALLERY", "", MenuCommand::ToggleGallery, galleryActive_)}},
        Menu{"SOUND", {check("VOICE CHECK", "", MenuCommand::ToggleVoiceCheck, voiceCheckVisible_)}},
        Menu{"SETTINGS", {check("SETTINGS", "", MenuCommand::ToggleSettings, settingsVisible_)}},
    };
  }

  void MapViewer::runMenuCommand(MenuCommand command)
  {
    const auto hit = [this](int kind) {
      HarnessRequest request;
      request.kind = HarnessRequest::Kind::Hit;
      request.hitKind = kind;
      harnessRequests_.push_back(request);
    };
    switch (command)
    {
    case MenuCommand::ToggleEntityTree:
      entityTreeVisible_ = !entityTreeVisible_;
      break;
    case MenuCommand::ToggleInset:
      flyCameraInset_ = !flyCameraInset_;
      std::cout << "[fly camera] game view inset " << (flyCameraInset_ ? "on" : "off") << '\n';
      break;
    case MenuCommand::ToggleWholeMap:
      flyCameraWholeMap_ = !flyCameraWholeMap_;
      std::cout << "[fly camera] map: " << (flyCameraWholeMap_ ? "whole map" : "game draw list") << '\n';
      break;
    case MenuCommand::SnapToGame:
      snapFlyCameraToGame();
      break;
    case MenuCommand::TogglePlayerParams:
      playerParamsVisible_ = !playerParamsVisible_;
      break;
    case MenuCommand::ToggleInventory:
      inventoryVisible_ = !inventoryVisible_;
      break;
    case MenuCommand::ToggleItems:
      itemsVisible_ = !itemsVisible_;
      break;
    case MenuCommand::ToggleSettings:
      settingsVisible_ = !settingsVisible_;
      break;
    case MenuCommand::ToggleVoiceCheck:
      voiceCheckVisible_ = !voiceCheckVisible_;
      voiceCheckTyped_.reset();
      break;
    case MenuCommand::ToggleMapSelect:
      mapSelectVisible_ = !mapSelectVisible_;
      if (mapSelectSection_ < 0)
      {
        const auto scene = loadedDiscScene();
        mapSelectSection_ =
            scene.has_value() && scene->section < kMapSelectSectionCount ? static_cast<int>(scene->section) : 0;
      }
      break;
    case MenuCommand::OpenStoryMap:
      storyMapRequested_ = true;
      break;
    case MenuCommand::ToggleGallery:
    {
      // The runtime owns the shelf, so it does the opening and closing.
      HarnessRequest request;
      request.kind = HarnessRequest::Kind::ToggleGallery;
      harnessRequests_.push_back(request);
      break;
    }
    case MenuCommand::Heal:
    {
      HarnessRequest request;
      request.kind = HarnessRequest::Kind::Heal;
      harnessRequests_.push_back(request);
      break;
    }
    case MenuCommand::HitScratch: hit(1); break;
    case MenuCommand::HitHit: hit(2); break;
    case MenuCommand::HitKnockback: hit(3); break;
    case MenuCommand::HitFlatten: hit(4); break;
    case MenuCommand::HitLethal: hit(5); break;
    }
  }

  void MapViewer::updateMenuBar(orphen::port::InputSnapshot &input)
  {
    pointerInWindow_ = input.pointerInWindow;
    pointerX_ = input.pointerX;
    pointerY_ = input.pointerY;

    const MenuBar bar = menuBar();
    MenuBarLayout layout = layoutMenuBar(lastFramebufferWidth_, lastFramebufferHeight_, bar, openMenu_);
    // With a menu open, sliding along the bar opens the one under the pointer,
    // the way a desktop menu bar does.
    if (openMenu_ >= 0 && input.pointerInWindow)
    {
      const int title = layout.titleAt(input.pointerX, input.pointerY);
      if (title >= 0 && title != openMenu_)
      {
        openMenu_ = title;
        layout = layoutMenuBar(lastFramebufferWidth_, lastFramebufferHeight_, bar, openMenu_);
      }
    }
    const std::vector<OpenToolPanel> panels = toolPanels(lastFramebufferWidth_, lastFramebufferHeight_);
    const auto overMenus = [&](int x, int y) {
      return layout.covers(x, y) ||
             std::any_of(panels.begin(), panels.end(), [&](const OpenToolPanel &open) { return open.panel.covers(x, y); });
    };

    if (input.harnessUiClickRequested)
    {
      const int x = input.harnessUiClickX;
      const int y = input.harnessUiClickY;
      bool consumed = true;
      // A click anywhere takes the keyboard off the id box, keeping what was
      // typed -- except on the box itself, which leaves it typing.
      const bool onVoiceField = std::any_of(panels.begin(), panels.end(), [&](const OpenToolPanel &open) {
        return open.kind == ToolPanelKind::VoiceCheck && open.panel.buttonAt(x, y) == kVoiceCheckFieldButton;
      });
      if (!onVoiceField)
      {
        commitVoiceCheckTyped();
      }
      // Panels are hit-tested top-most first, which is the reverse of the
      // order they are drawn in.
      const auto panel = std::find_if(panels.rbegin(), panels.rend(),
                                      [&](const OpenToolPanel &open) { return open.panel.covers(x, y); });
      if (const int title = layout.titleAt(x, y); title >= 0)
      {
        openMenu_ = openMenu_ == title ? -1 : title;
      }
      else if (openMenu_ >= 0)
      {
        // An item runs; anywhere else just closes the menu. Either way the
        // click is spent.
        if (const int item = layout.itemAt(x, y); item >= 0)
        {
          runMenuCommand(bar[static_cast<std::size_t>(openMenu_)].items[static_cast<std::size_t>(item)].command);
        }
        openMenu_ = -1;
      }
      else if (panel != panels.rend())
      {
        if (panel->kind == ToolPanelKind::Gallery && panel->panel.closeAt(x, y))
        {
          runMenuCommand(MenuCommand::ToggleGallery);
        }
        else if (panel->kind == ToolPanelKind::Gallery &&
                 panel->panel.buttonAt(x, y) == kGalleryShowAllButton)
        {
          galleryShowingAll_ = !galleryShowingAll_;
          aimGalleryCamera(false);
        }
        else if (panel->panel.closeAt(x, y))
        {
          toolPanelVisible(panel->kind) = false;
          if (panel->kind == ToolPanelKind::VoiceCheck)
          {
            voiceCheckTyped_.reset();
          }
        }
        else if (const auto button = panel->panel.buttonAt(x, y); button.has_value())
        {
          if (panel->kind == ToolPanelKind::Settings)
          {
            settings_.volumePercent = std::clamp(settings_.volumePercent + settingsVolumeDelta(*button), 0, 100);
          }
          else if (panel->kind == ToolPanelKind::VoiceCheck)
          {
            if (*button == kVoiceCheckFieldButton)
            {
              // Starts empty, so typing replaces the id rather than appending.
              if (!voiceCheckTyped_.has_value())
              {
                voiceCheckTyped_ = std::string();
              }
            }
            else if (*button == kVoiceCheckStopButton)
            {
              HarnessRequest request;
              request.kind = HarnessRequest::Kind::StopVoice;
              harnessRequests_.push_back(request);
            }
            else if (*button >= kVoiceCheckPlayButtonBase)
            {
              playVoiceCheck(*button - kVoiceCheckPlayButtonBase);
            }
            else
            {
              stepVoiceCheckId(voiceCheckStep(*button));
            }
          }
          else if (panel->kind == ToolPanelKind::MapSelect)
          {
            if (*button >= kMapSelectEntryButtonBase)
            {
              HarnessRequest request;
              request.kind = HarnessRequest::Kind::SelectMap;
              request.mapSection = mapSelectSection_;
              request.mapPosition = *button - kMapSelectEntryButtonBase;
              harnessRequests_.push_back(request);
            }
            else
            {
              // FUN_00268E20: past either end of 0..0xE wraps to the other.
              const int step = *button == kMapSelectNextButton ? 1 : kMapSelectSectionCount - 1;
              mapSelectSection_ = (mapSelectSection_ + step) % kMapSelectSectionCount;
            }
          }
          else if (const auto request = toolPanelRequest(panel->kind, *button); request.has_value())
          {
            harnessRequests_.push_back(*request);
          }
        }
      }
      else
      {
        consumed = layout.covers(x, y);
      }
      if (consumed)
      {
        input.harnessUiClickRequested = false;
      }
    }
    if (input.pointerInWindow && (openMenu_ >= 0 || overMenus(input.pointerX, input.pointerY)))
    {
      // Nothing under an open menu or a panel hovers.
      input.pointerInWindow = false;
    }
  }

  bool &MapViewer::toolPanelVisible(ToolPanelKind kind)
  {
    switch (kind)
    {
    case ToolPanelKind::PlayerParams:
      return playerParamsVisible_;
    case ToolPanelKind::Inventory:
      return inventoryVisible_;
    case ToolPanelKind::Settings:
      return settingsVisible_;
    case ToolPanelKind::VoiceCheck:
      return voiceCheckVisible_;
    case ToolPanelKind::MapSelect:
      return mapSelectVisible_;
    case ToolPanelKind::Gallery:
      return galleryActive_;
    case ToolPanelKind::Items:
      break;
    }
    return itemsVisible_;
  }

  bool MapViewer::toolPanelVisible(ToolPanelKind kind) const
  {
    switch (kind)
    {
    case ToolPanelKind::PlayerParams:
      return playerParamsVisible_;
    case ToolPanelKind::Inventory:
      return inventoryVisible_;
    case ToolPanelKind::Settings:
      return settingsVisible_;
    case ToolPanelKind::VoiceCheck:
      return voiceCheckVisible_;
    case ToolPanelKind::MapSelect:
      return mapSelectVisible_;
    case ToolPanelKind::Gallery:
      return galleryActive_;
    case ToolPanelKind::Items:
      break;
    }
    return itemsVisible_;
  }

  void MapViewer::stepVoiceCheckId(int delta)
  {
    const int count = voiceCheck_.entryCount;
    if (count <= 0)
    {
      return;
    }
    voiceCheckTyped_.reset();
    voiceCheckVoiceId_ += delta;
    if (voiceCheckVoiceId_ < 1)
    {
      voiceCheckVoiceId_ = count;
    }
    else if (voiceCheckVoiceId_ > count)
    {
      voiceCheckVoiceId_ = 1;
    }
  }

  void MapViewer::playVoiceCheck(int clip)
  {
    HarnessRequest request;
    request.kind = HarnessRequest::Kind::PlayVoice;
    request.voiceId = voiceCheckVoiceId_;
    request.clip = clip;
    harnessRequests_.push_back(request);
  }

  bool MapViewer::commitVoiceCheckTyped()
  {
    if (!voiceCheckTyped_.has_value())
    {
      return false;
    }
    const std::string typed = *voiceCheckTyped_;
    voiceCheckTyped_.reset();
    if (typed.empty())
    {
      return false;
    }
    voiceCheckVoiceId_ = std::clamp(std::stoi(typed), 1, std::max(1, voiceCheck_.entryCount));
    return true;
  }

  void MapViewer::updateTextEntry(const orphen::port::InputSnapshot &input)
  {
    if (!textEntryActive())
    {
      return;
    }
    std::string &typed = *voiceCheckTyped_;
    for (int erase = 0; erase < input.textEntryBackspaces && !typed.empty(); ++erase)
    {
      typed.pop_back();
    }
    for (const char digit : input.textEntryDigits)
    {
      // Five digits covers the table, whose entries are 13 KB of words.
      if (typed.size() < 5 && !(typed.empty() && digit == '0'))
      {
        typed.push_back(digit);
      }
    }
    if (input.textEntryCancelRequested)
    {
      voiceCheckTyped_.reset();
    }
    else if (input.textEntryCommitRequested && commitVoiceCheckTyped())
    {
      // Return plays what was typed: type an id, hear it.
      playVoiceCheck(0);
    }
  }

  std::vector<MapViewer::OpenToolPanel> MapViewer::toolPanels(int framebufferWidth, int framebufferHeight) const
  {
    std::vector<OpenToolPanel> panels;
    const float scale = panel::scaleFor(framebufferHeight);
    const float screenWidth = static_cast<float>(framebufferWidth) / scale;
    const float firstTop = static_cast<float>(panel::kMenuBarHeight + panel::kMargin);
    const float bottom = static_cast<float>(framebufferHeight) / scale - panel::kMargin;
    // Each open panel goes under the last one, or starts a new column when it
    // would run off the bottom. Then the columns are centred as a group,
    // between the tree and the game inset at the window sizes the harness
    // usually runs at.
    struct Placed
    {
      ToolPanelKind kind;
      int column;
      float top;
    };
    std::vector<Placed> placed;
    std::vector<float> columnWidths;
    float top = firstTop;
    const auto build = [&](ToolPanelKind kind, float left, float at) {
      switch (kind)
      {
      case ToolPanelKind::PlayerParams:
        return buildPlayerParamsPanel(scale, left, at, playerParams_);
      case ToolPanelKind::Inventory:
        return buildInventoryPanel(scale, left, at, inventory_);
      case ToolPanelKind::Settings:
        return buildSettingsPanel(scale, left, at, settings_);
      case ToolPanelKind::VoiceCheck:
        return buildVoiceCheckPanel(scale, left, at, voiceCheck_, voiceCheckTyped_);
      case ToolPanelKind::MapSelect:
      {
        // Built twice: once to find the entry under the pointer, once to name
        // its scene. The hint has a row of its own, so the grid is the same.
        std::optional<int> hovered;
        if (pointerInWindow_ && openMenu_ < 0)
        {
          const auto button = buildMapSelectPanel(scale, left, at, mapSelect_, std::nullopt).buttonAt(pointerX_, pointerY_);
          if (button.has_value() && *button >= kMapSelectEntryButtonBase)
          {
            hovered = *button - kMapSelectEntryButtonBase;
          }
        }
        return buildMapSelectPanel(scale, left, at, mapSelect_, hovered);
      }
      case ToolPanelKind::Gallery:
        return buildGalleryPanel(scale, left, at, galleryView_, galleryShowingAll_);
      case ToolPanelKind::Items:
        break;
      }
      return buildItemsPanel(scale, left, at, inventory_);
    };
    // The gallery's panel stands on its own at the left, where the entity tree
    // would be, so the shelf in the middle of the window stays clear.
    if (galleryActive_)
    {
      panels.push_back(OpenToolPanel{ToolPanelKind::Gallery,
                                     build(ToolPanelKind::Gallery, static_cast<float>(panel::kMargin), firstTop)});
    }
    for (const ToolPanelKind kind :
         {ToolPanelKind::PlayerParams, ToolPanelKind::Inventory, ToolPanelKind::Items, ToolPanelKind::MapSelect,
          ToolPanelKind::VoiceCheck, ToolPanelKind::Settings})
    {
      if (!toolPanelVisible(kind))
      {
        continue;
      }
      const auto box = build(kind, 0.0f, 0.0f).box();
      if (columnWidths.empty() || (top > firstTop && top + box.height > bottom))
      {
        columnWidths.push_back(0.0f);
        top = firstTop;
      }
      columnWidths.back() = std::max(columnWidths.back(), box.width);
      placed.push_back(Placed{kind, static_cast<int>(columnWidths.size()) - 1, top});
      top += box.height + panel::kMargin;
    }

    float groupWidth = 0.0f;
    for (const float width : columnWidths)
    {
      groupWidth += width + (groupWidth > 0.0f ? panel::kMargin : 0.0f);
    }
    std::vector<float> columnLefts;
    float left = std::max(static_cast<float>(panel::kMargin), (screenWidth - groupWidth) * 0.5f);
    for (const float width : columnWidths)
    {
      columnLefts.push_back(left);
      left += width + panel::kMargin;
    }
    for (const auto &at : placed)
    {
      panels.push_back(OpenToolPanel{at.kind, build(at.kind, columnLefts[static_cast<std::size_t>(at.column)], at.top)});
    }
    return panels;
  }

  bool MapViewer::harnessUiCovers(int pixelX, int pixelY) const
  {
    if (!flyCameraActive_)
    {
      return false;
    }
    // An open menu takes every click: the one that lands outside it closes it.
    if (openMenu_ >= 0)
    {
      return true;
    }
    const MenuBarLayout layout = layoutMenuBar(lastFramebufferWidth_, lastFramebufferHeight_, menuBar(), openMenu_);
    const auto panels = toolPanels(lastFramebufferWidth_, lastFramebufferHeight_);
    return layout.covers(pixelX, pixelY) ||
           std::any_of(panels.begin(), panels.end(),
                       [&](const OpenToolPanel &open) { return open.panel.covers(pixelX, pixelY); }) ||
           entityTreeCovers(pixelX, pixelY);
  }

  std::vector<HarnessRequest> MapViewer::takeHarnessRequests()
  {
    std::vector<HarnessRequest> requests;
    requests.swap(harnessRequests_);
    return requests;
  }

  void MapViewer::updateEntityTree(const orphen::port::InputSnapshot &input)
  {
    if (input.toggleEntityTreeRequested)
    {
      runMenuCommand(MenuCommand::ToggleEntityTree);
    }
    // An entity that has left the pool takes its selection with it, and the
    // inspector window closes.
    if (selectedEntitySlot_.has_value() &&
        std::none_of(entityTree_.begin(), entityTree_.end(),
                     [&](const EntityTreeEntry &entry) { return entry.slot == *selectedEntitySlot_; }))
    {
      selectedEntitySlot_.reset();
    }
    // So does a primitive whose map has been replaced under it.
    if (selectedMapPrimitive_.has_value() &&
        (selectedMapPrimitiveGeneration_ != loadedMapGeneration_ || !map_.has_value() ||
         *selectedMapPrimitive_ >= map_->DAT_003556ac_dRecords80.size()))
    {
      selectedMapPrimitive_.reset();
    }
    if (input.entityInspectorCloseRequested)
    {
      selectedEntitySlot_.reset();
      selectedMapPrimitive_.reset();
    }
    if (!selectedEntitySlot_.has_value() && !selectedMapPrimitive_.has_value())
    {
      entityInspectorLines_.clear();
      entityInspectorScroll_ = 0;
    }
    entityInspectorScroll_ = std::clamp(entityInspectorScroll_ - input.entityInspectorScrollSteps * 3, 0,
                                        std::max(0, static_cast<int>(entityInspectorLines_.size()) - 1));

    entityTreeHoveredRow_ = -1;
    if (!entityTreeVisible_ || entityTree_.empty())
    {
      return;
    }
    const EntityTreeLayout layout = entityTreeLayout(lastFramebufferWidth_, lastFramebufferHeight_);
    entityTreeScroll_ = layout.firstRow;
    if (input.pointerInWindow && layout.covers(input.pointerX, input.pointerY))
    {
      entityTreeScroll_ = std::clamp(entityTreeScroll_ - input.flySpeedSteps * 3, 0,
                                     std::max(0, layout.rowCount - layout.visibleRows));
      entityTreeHoveredRow_ = layout.rowAt(input.pointerX, input.pointerY);
    }
    if (input.harnessUiClickRequested)
    {
      const int row = layout.rowAt(input.harnessUiClickX, input.harnessUiClickY);
      if (row >= 0)
      {
        // Clicking the selected row again frames it again, which is how to
        // catch up with something that has walked off.
        selectEntity(entityTree_[static_cast<std::size_t>(row)].slot);
      }
    }
  }

  bool MapViewer::selectEntity(std::size_t slot, bool frame)
  {
    const auto entry = std::find_if(entityTree_.begin(), entityTree_.end(),
                                    [&](const EntityTreeEntry &candidate) { return candidate.slot == slot; });
    if (!flyCameraActive_ || entry == entityTree_.end())
    {
      return false;
    }
    if (selectedEntitySlot_ != slot)
    {
      entityInspectorScroll_ = 0;
    }
    selectedEntitySlot_ = slot;
    selectedMapPrimitive_.reset();
    if (!frame)
    {
      return true;
    }
    const float halfHeight = entry->height * 0.5f;
    flyCamera_.frame({entry->origin.x, entry->origin.y, entry->origin.z + halfHeight},
                     std::max({entry->radius, halfHeight, 0.25f}));
    return true;
  }

  void MapViewer::updateWorldPick(const orphen::port::InputSnapshot &input)
  {
    hoveredMapPrimitive_.reset();
    if (!map_.has_value() || !probeMatricesValid_)
    {
      return;
    }
    // Last frame's matrices, the picture the pointer is over. The probe in
    // update() builds its ray the same way.
    const auto rayThrough = [&](int pixelX, int pixelY, orphen::ported::psm2::Vec3 &origin,
                                orphen::ported::psm2::Vec3 &direction) {
      return unprojectPixel(probeModelView_, probeProjection_, lastFramebufferWidth_, lastFramebufferHeight_,
                            pixelX, pixelY, origin, direction);
    };
    const auto &drawList = flyViewMapDrawList();

    // Map primitives only: the entity probe poses every drawn triangle, which
    // is fine once per click and not wanted every frame. So an entity standing
    // in front of a primitive does not stop the primitive tinting.
    orphen::ported::psm2::Vec3 origin{};
    orphen::ported::psm2::Vec3 direction{};
    if (input.pointerInWindow && !entityTreeCovers(input.pointerX, input.pointerY) &&
        rayThrough(input.pointerX, input.pointerY, origin, direction))
    {
      if (const auto hit = pickMapPrimitive(*map_, drawList, origin, direction); hit.has_value())
      {
        hoveredMapPrimitive_ = hit->primitiveIndex;
      }
    }

    // main() has already moved a click on the tree out of probeRequested.
    if (!input.probeRequested || !rayThrough(input.probeX, input.probeY, origin, direction))
    {
      return;
    }
    // Whichever is nearer along the ray: the map, or an entity triangle that
    // was drawn.
    const auto mapHit = pickMapPrimitive(*map_, drawList, origin, direction);
    const auto entityHits = probeEntityRay(sceneObjectViews_, origin, direction);
    const auto entityHit = std::find_if(entityHits.begin(), entityHits.end(), [](const ProbeHit &hit) {
      return hit.skipReason == ProbeSkipReason::kDrawn;
    });
    if (entityHit != entityHits.end() && (!mapHit.has_value() || entityHit->distance <= mapHit->distance) &&
        selectEntity(entityHit->slot, false))
    {
      std::cout << "[pick] entity slot " << entityHit->slot << " type 0x" << std::hex << entityHit->typeId
                << std::dec << '\n';
      return;
    }
    if (mapHit.has_value())
    {
      if (selectedMapPrimitive_ != mapHit->primitiveIndex)
      {
        entityInspectorScroll_ = 0;
      }
      selectedMapPrimitive_ = mapHit->primitiveIndex;
      selectedMapPrimitiveGeneration_ = loadedMapGeneration_;
      selectedEntitySlot_.reset();
      std::cout << "[pick] map primitive #" << mapHit->primitiveIndex << '\n';
    }
  }

  const std::vector<orphen::ported::render::MapDrawItem> &MapViewer::flyViewMapDrawList() const
  {
    return flyCameraWholeMap_ ? wholeMapDrawList() : mapDrawList_;
  }

  std::optional<std::size_t> MapViewer::inspectedMapPrimitive() const
  {
    return flyCameraActive_ ? selectedMapPrimitive_ : std::nullopt;
  }

  std::optional<orphen::ported::render::MapDrawItem> MapViewer::flyViewDrawItem(std::size_t primitiveIndex) const
  {
    for (const auto &item : flyViewMapDrawList())
    {
      if (item.primitiveIndex == primitiveIndex)
      {
        return item;
      }
    }
    return std::nullopt;
  }

  EntityTreeLayout MapViewer::entityTreeLayout(int framebufferWidth, int framebufferHeight) const
  {
    return layoutEntityTree(framebufferWidth, framebufferHeight, entityTree_, entityTreeScroll_);
  }

  bool MapViewer::entityTreeCovers(int pixelX, int pixelY) const
  {
    return flyCameraActive_ && !galleryActive_ && entityTreeVisible_ && !entityTree_.empty() &&
           entityTreeLayout(lastFramebufferWidth_, lastFramebufferHeight_).covers(pixelX, pixelY);
  }

  std::optional<std::size_t> MapViewer::inspectedEntitySlot() const
  {
    return flyCameraActive_ ? selectedEntitySlot_ : std::nullopt;
  }

  void MapViewer::renderEntityInspector(int framebufferWidth, int framebufferHeight) const
  {
    drawEntityInspector(debugText_, debugFont(), framebufferWidth, framebufferHeight, entityInspectorLines_,
                        entityInspectorScroll_);
  }

  DebugFont MapViewer::debugFont() const
  {
    DebugFont font;
    if (textureSlots_ != nullptr &&
        static_cast<std::size_t>(orphen::ported::debug::text::kFontTextureSlot) < slotTextureIds_.size())
    {
      font.texture = slotTextureIds_[orphen::ported::debug::text::kFontTextureSlot];
      const auto &slotState = textureSlots_->slot(orphen::ported::debug::text::kFontTextureSlot);
      font.width = slotState.texture.width;
      font.height = slotState.texture.height;
    }
    return font;
  }

  void MapViewer::snapFlyCameraToGame()
  {
    if (renderCamera_.has_value())
    {
      flyCamera_.snapTo(*renderCamera_);
      return;
    }
    // The free viewer has no game camera to start from: stand back from the
    // map's centre along -y, looking along +y and a little down.
    const auto centre = map_.has_value() ? boundsCenter(map_->bounds) : orphen::ported::psm2::Vec3{};
    const float radius = map_.has_value() ? boundsRadius(map_->bounds) : 12.0f;
    flyCamera_.placeAt({centre.x, centre.y - radius * 0.7f, centre.z + radius * 0.5f},
                       static_cast<float>(kPi * 0.5), -0.6f);
  }

  // Every primitive the visibility pass could consider, in record order, fully
  // opaque. Bucket INT_MIN puts every entity after the map, so models lean on
  // the depth buffer the way the free viewer's do. Rebuilt only when the map
  // changes.
  const std::vector<orphen::ported::render::MapDrawItem> &MapViewer::wholeMapDrawList() const
  {
    if (wholeMapDrawListGeneration_ != loadedMapGeneration_)
    {
      wholeMapDrawList_.clear();
      if (map_.has_value())
      {
        const auto &records = map_->DAT_003556ac_dRecords80;
        for (std::size_t primitiveIndex = 0; primitiveIndex < records.size(); ++primitiveIndex)
        {
          if ((records[primitiveIndex].primitiveFlags & kRecord80HiddenBit) != 0)
          {
            continue;
          }
          orphen::ported::render::MapDrawItem item;
          item.primitiveIndex = primitiveIndex;
          item.depthBucket = std::numeric_limits<int>::min();
          wholeMapDrawList_.push_back(item);
        }
      }
      wholeMapDrawListGeneration_ = loadedMapGeneration_;
    }
    return wholeMapDrawList_;
  }

  // FUN_0020f3e0's draw, the second entity pass.
  //
  // The quads arrive in the original's view space, so the modelview goes to
  // identity and the scene's own projection does the perspective divide. That
  // is what makes a sprite depth-test against the world without this pass
  // knowing anything about the camera.
  //
  // Depth *writes* stay off for every mode. The original's sprites are drawn
  // after the world with their own ordering and never occlude each other
  // through the buffer -- back-to-front within a strip is the record order
  // FUN_0020f510 walks, and across entities it is the pool order, both of which
  // are already baked into the list.
  void MapViewer::drawSpriteQuads(const float *modelView, int firstBucket, int lastBucket) const
  {
    const auto inRange = [firstBucket, lastBucket](const orphen::ported::render::SpriteQuad &quad) {
      return quad.displayListBucket >= firstBucket && quad.displayListBucket <= lastBucket;
    };
    if (textureSlots_ == nullptr || std::none_of(spriteQuads_.begin(), spriteQuads_.end(), inRange))
    {
      return;
    }

    glMatrixMode(GL_MODELVIEW);
    glPushMatrix();
    if (modelView != nullptr)
    {
      glLoadMatrixf(modelView);
    }
    else
    {
      glLoadIdentity();
    }

    const GLboolean cullWasEnabled = glIsEnabled(GL_CULL_FACE);
    const GLboolean fogWasEnabled = glIsEnabled(GL_FOG);
    glDisable(GL_CULL_FACE);
    // PRIM's FGE bit is clear in both of FUN_0020f510's PRIM words (0x0D and
    // 0x1D), so a sprite is never fogged however far away it is.
    glDisable(GL_FOG);
    glEnable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    glEnable(GL_TEXTURE_2D);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);

    // **Discard fully transparent texels.** The GS's alpha test is ATST
    // GREATER for the whole frame -- see docs/map_cutout_alpha_test.md -- and
    // this pass was the one path that did not model it. A blended record hides
    // its alpha-0 texels through the blend, so nothing noticed; a record with
    // **blend mode 0** does not, and draws them as solid palette colour.
    //
    // The type 0x58 field HP gauge is what exposed it. Its four records stack a
    // green liquid sphere, a black drain cap, an ornate ring and a glass
    // highlight, and the ring -- mode 0, 62x47, with an alpha-0 hole in the
    // middle for the orb to show through -- was painting that hole opaque brown
    // over the two records beneath it. The gauge had a fill level the whole
    // time; it was buried under its own frame.
    glEnable(GL_ALPHA_TEST);
    glAlphaFunc(GL_GREATER, 0.0f);

    unsigned int boundTexture = 0;
    int currentMode = -1;
    bool depthTestOn = true;
    bool texturingOn = true;
    for (const auto &quad : spriteQuads_)
    {
      if (!inRange(quad))
      {
        continue;
      }
      // An untextured quad -- FUN_0020e840's motion trails, the only source --
      // carries no slot at all, and its PRIM word has TME clear.
      const orphen::ported::resource::BmpaTexture *image = nullptr;
      if (!quad.untextured)
      {
        const auto slot = static_cast<std::size_t>(quad.textureSlot);
        if (quad.textureSlot < 0 || slot >= slotTextureIds_.size() || slotTextureIds_[slot] == 0)
        {
          continue;
        }
        image = &textureSlots_->slot(slot).texture;
        if (image->width == 0 || image->height == 0)
        {
          continue;
        }
        // A slot at or above 0x18 is a PSMT4 page and the record names the CSA
        // window; the bank view is a separate GL texture of the same size. The
        // HUD path has done this since the pentagon; the sprite path was still
        // reading those sheets as 8-bit pages.
        const unsigned int wanted = quad.clutBank >= 0
                                        ? clutBankTexture(quad.textureSlot, quad.clutBank)
                                        : slotTextureIds_[slot];
        if (wanted == 0)
        {
          continue;
        }
        if (wanted != boundTexture)
        {
          boundTexture = wanted;
          glBindTexture(GL_TEXTURE_2D, boundTexture);
        }
      }
      if (quad.untextured == texturingOn)
      {
        texturingOn = !quad.untextured;
        if (texturingOn)
        {
          glEnable(GL_TEXTURE_2D);
        }
        else
        {
          glDisable(GL_TEXTURE_2D);
        }
      }
      if (quad.blendMode != currentMode)
      {
        currentMode = quad.blendMode;
        // The same 0..3 the map and PSC3 paths use. Mode 0 leaves ABE off, so
        // it is the one that does not blend at all.
        if (currentMode == 0)
        {
          glDisable(GL_BLEND);
        }
        else
        {
          setMapBlendState(currentMode, true);
        }
        // setMapBlendState also touches the depth mask; this pass never writes.
        glDepthMask(GL_FALSE);
      }

      if (quad.depthTest != depthTestOn)
      {
        // The 0x1005 bucket reaches the GS with a z of 0xFFFF, which is nearer
        // than anything the world can write, so it never fails the test.
        depthTestOn = quad.depthTest;
        if (depthTestOn)
        {
          glEnable(GL_DEPTH_TEST);
        }
        else
        {
          glDisable(GL_DEPTH_TEST);
        }
      }

      glColor4f(quad.colour[0], quad.colour[1], quad.colour[2], quad.colour[3]);

      if (quad.untextured)
      {
        // PRIM 0x0D: IIP set, so the four corner colours are interpolated
        // across the quad. That gradient is the whole of the trail's fade.
        glBegin(GL_QUADS);
        for (int corner = 0; corner < 4; ++corner)
        {
          glColor4f(quad.cornerColour[corner][0],
                    quad.cornerColour[corner][1],
                    quad.cornerColour[corner][2],
                    quad.cornerColour[corner][3]);
          glVertex3f(quad.cornerX[corner], quad.cornerY[corner], quad.cornerZ[corner]);
        }
        glEnd();
        continue;
      }

      const auto &texture = *image;

      // The UVs are the ones the GS packet carries. FUN_0020f510 writes
      // `u + (width1 - 1)` for the far corner and the GS samples [u0, u1), so
      // the span is the record's real extent with nothing added here.
      const float u0 = quad.u0 / static_cast<float>(texture.width);
      const float u1 = quad.u1 / static_cast<float>(texture.width);
      const float v0 = quad.v0 / static_cast<float>(texture.height);
      const float v1 = quad.v1 / static_cast<float>(texture.height);

      glBegin(GL_QUADS);
      if (quad.oriented)
      {
        // A world-space quad: four corners, four depths, four texels. The hit
        // sparks are the only source, and their packet lists the corners in the
        // order FUN_00220c00 built them, so they need no rewinding here.
        for (int corner = 0; corner < 4; ++corner)
        {
          glTexCoord2f(quad.cornerU[corner] / static_cast<float>(texture.width),
                       quad.cornerV[corner] / static_cast<float>(texture.height));
          glVertex3f(quad.cornerX[corner], quad.cornerY[corner], quad.cornerZ[corner]);
        }
      }
      else
      {
        glTexCoord2f(u0, v0);
        glVertex3f(quad.x0, quad.y0, quad.viewZ);
        glTexCoord2f(u1, v0);
        glVertex3f(quad.x1, quad.y0, quad.viewZ);
        glTexCoord2f(u1, v1);
        glVertex3f(quad.x1, quad.y1, quad.viewZ);
        glTexCoord2f(u0, v1);
        glVertex3f(quad.x0, quad.y1, quad.viewZ);
      }
      glEnd();
    }

    glBindTexture(GL_TEXTURE_2D, 0);
    glDisable(GL_TEXTURE_2D);
    glDisable(GL_BLEND);
    glEnable(GL_DEPTH_TEST);
    glDepthMask(GL_TRUE);
    glDisable(GL_ALPHA_TEST);
    glColor4f(1.0f, 1.0f, 1.0f, 1.0f);
    if (fogWasEnabled == GL_TRUE)
    {
      glEnable(GL_FOG);
    }
    if (cullWasEnabled == GL_TRUE)
    {
      glEnable(GL_CULL_FACE);
    }

    glMatrixMode(GL_MODELVIEW);
    glPopMatrix();
  }

  void MapViewer::render(int framebufferWidth, int framebufferHeight) const
  {
    if (galleryActive_)
    {
      renderGalleryPass(framebufferWidth, framebufferHeight);
      drawMenusAndPanels(framebufferWidth, framebufferHeight);
      return;
    }
    if (!flyCameraActive_)
    {
      renderPass(framebufferWidth, framebufferHeight, false);
      return;
    }

    if (flyCameraInset_)
    {
      // The game's own frame first, exactly as it would have been shown. Its
      // last step copies the finished picture into the frame-feedback texture
      // -- world, smear, bars, fade and subtitles, none of the harness's text
      // -- and that copy is the inset. Then the window is cleared back to what
      // main() cleared it to and the fly view goes over it.
      GLfloat clearColour[4] = {0.0f, 0.0f, 0.0f, 1.0f};
      glGetFloatv(GL_COLOR_CLEAR_VALUE, clearColour);
      renderPass(framebufferWidth, framebufferHeight, false);
      glViewport(0, 0, framebufferWidth, framebufferHeight);
      glClearColor(clearColour[0], clearColour[1], clearColour[2], clearColour[3]);
      glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    }
    renderPass(framebufferWidth, framebufferHeight, true);
    if (flyCameraInset_)
    {
      drawFlyCameraInset(framebufferWidth, framebufferHeight);
    }
    drawMenusAndPanels(framebufferWidth, framebufferHeight);
  }

  // After the inset, so a panel or an open menu lies over it; the menu bar
  // last, so a dropdown lies over every panel.
  void MapViewer::drawMenusAndPanels(int framebufferWidth, int framebufferHeight) const
  {
    const DebugFont font = debugFont();
    const bool pointer = pointerInWindow_ && openMenu_ < 0;
    for (const auto &open : toolPanels(framebufferWidth, framebufferHeight))
    {
      open.panel.draw(debugText_, font, framebufferWidth, framebufferHeight,
                      pointer ? open.panel.buttonAt(pointerX_, pointerY_) : std::nullopt,
                      pointer && open.panel.closeAt(pointerX_, pointerY_));
    }
    const MenuBar bar = menuBar();
    const MenuBarLayout menuLayout = layoutMenuBar(framebufferWidth, framebufferHeight, bar, openMenu_);
    drawMenuBar(debugText_, font, framebufferWidth, framebufferHeight, menuLayout, bar,
                pointerInWindow_ ? menuLayout.titleAt(pointerX_, pointerY_) : -1,
                pointerInWindow_ ? menuLayout.itemAt(pointerX_, pointerY_) : -1);
  }

  // The fly view's corner picture: the frame-feedback texture the game pass
  // just filled, a third of the window wide in the top-right corner, framed in
  // the gizmo's yellow.
  void MapViewer::drawFlyCameraInset(int framebufferWidth, int framebufferHeight) const
  {
    if (frameFeedbackTexture_ == 0 || frameFeedbackCapturedWidth_ <= 0 || frameFeedbackCapturedHeight_ <= 0)
    {
      return;
    }

    constexpr float kWidthFraction = 0.33f;
    constexpr float kMargin = 12.0f;
    constexpr float kBorder = 2.0f;
    const float width = static_cast<float>(framebufferWidth) * kWidthFraction;
    const float height = width * static_cast<float>(frameFeedbackCapturedHeight_) /
                         static_cast<float>(frameFeedbackCapturedWidth_);
    const float left = static_cast<float>(framebufferWidth) - kMargin - width;
    // Below the fly view's menu bar.
    const float top = kMargin + static_cast<float>(panel::kMenuBarHeight) * panel::scaleFor(framebufferHeight);
    const float usedU =
        static_cast<float>(frameFeedbackCapturedWidth_) / static_cast<float>(frameFeedbackTextureWidth_);
    const float usedV =
        static_cast<float>(frameFeedbackCapturedHeight_) / static_cast<float>(frameFeedbackTextureHeight_);

    glViewport(0, 0, framebufferWidth, framebufferHeight);
    glMatrixMode(GL_PROJECTION);
    glPushMatrix();
    glLoadIdentity();
    glOrtho(0.0, static_cast<double>(framebufferWidth), static_cast<double>(framebufferHeight), 0.0, -1.0, 1.0);
    glMatrixMode(GL_MODELVIEW);
    glPushMatrix();
    glLoadIdentity();

    const GLboolean depthWasEnabled = glIsEnabled(GL_DEPTH_TEST);
    const GLboolean textureWasEnabled = glIsEnabled(GL_TEXTURE_2D);
    const GLboolean fogWasEnabled = glIsEnabled(GL_FOG);
    const GLboolean blendWasEnabled = glIsEnabled(GL_BLEND);
    const GLboolean cullWasEnabled = glIsEnabled(GL_CULL_FACE);
    const GLboolean lightingWasEnabled = glIsEnabled(GL_LIGHTING);
    const GLboolean alphaTestWasEnabled = glIsEnabled(GL_ALPHA_TEST);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_FOG);
    glDisable(GL_CULL_FACE);
    glDisable(GL_LIGHTING);
    glDisable(GL_ALPHA_TEST);
    // Opaque: the back buffer's alpha is whatever the last blend left there.
    glDisable(GL_BLEND);

    glDisable(GL_TEXTURE_2D);
    glColor4f(1.0f, 0.85f, 0.2f, 1.0f);
    glBegin(GL_QUADS);
    glVertex2f(left - kBorder, top - kBorder);
    glVertex2f(left + width + kBorder, top - kBorder);
    glVertex2f(left + width + kBorder, top + height + kBorder);
    glVertex2f(left - kBorder, top + height + kBorder);
    glEnd();

    // glCopyTexSubImage2D copied bottom-up, so the picture's top is usedV.
    glEnable(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, frameFeedbackTexture_);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    glBegin(GL_QUADS);
    glTexCoord2f(0.0f, usedV);
    glVertex2f(left, top);
    glTexCoord2f(usedU, usedV);
    glVertex2f(left + width, top);
    glTexCoord2f(usedU, 0.0f);
    glVertex2f(left + width, top + height);
    glTexCoord2f(0.0f, 0.0f);
    glVertex2f(left, top + height);
    glEnd();
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    glBindTexture(GL_TEXTURE_2D, 0);
    glColor4f(1.0f, 1.0f, 1.0f, 1.0f);

    const auto restore = [](GLenum capability, GLboolean wasEnabled) {
      if (wasEnabled == GL_TRUE)
      {
        glEnable(capability);
      }
      else
      {
        glDisable(capability);
      }
    };
    restore(GL_DEPTH_TEST, depthWasEnabled);
    restore(GL_TEXTURE_2D, textureWasEnabled);
    restore(GL_FOG, fogWasEnabled);
    restore(GL_BLEND, blendWasEnabled);
    restore(GL_CULL_FACE, cullWasEnabled);
    restore(GL_LIGHTING, lightingWasEnabled);
    restore(GL_ALPHA_TEST, alphaTestWasEnabled);

    glMatrixMode(GL_MODELVIEW);
    glPopMatrix();
    glMatrixMode(GL_PROJECTION);
    glPopMatrix();
    glMatrixMode(GL_MODELVIEW);
  }

  void MapViewer::renderPass(int framebufferWidth, int framebufferHeight, bool flying) const
  {
    const auto prologueStart = std::chrono::steady_clock::now();
    ensureTexturesUploaded();
    ensureSlotTexturesUploaded();
    lastFramebufferWidth_ = framebufferWidth;
    lastFramebufferHeight_ = framebufferHeight;
    // The sprite list is drawn in bucket ranges now, so the tally spans all of
    // them.
    dialogueDrawTally_ = DialogueDrawTally{};
    g_sceneLighting = &sceneLighting_;
    // Last frame's capture, for any map primitive carrying a framebuffer
    // material slot. Set before the map is drawn and cleared with the rest of
    // the render globals; on the first frame of a scene the texture is still 0
    // and drawPrimitiveSlot leaves those passes out.
    g_framebufferSlot.texture = frameFeedbackTexture_;
    g_framebufferSlot.usedU =
        frameFeedbackTextureWidth_ > 0
            ? static_cast<float>(frameFeedbackCapturedWidth_) / static_cast<float>(frameFeedbackTextureWidth_)
            : 1.0f;
    g_framebufferSlot.usedV =
        frameFeedbackTextureHeight_ > 0
            ? static_cast<float>(frameFeedbackCapturedHeight_) / static_cast<float>(frameFeedbackTextureHeight_)
            : 1.0f;
    // The 0x3E pass's inputs, FUN_00200E38's per-frame upload.
    g_shine = ShinePass{};
    g_shine.camera = renderCamera_.has_value() ? &*renderCamera_ : nullptr;
    g_shine.cGpffffb6f0 = cGpffffb6f0_shineSource_;
    if (map_.has_value())
    {
      const auto track1 = orphen::ported::psm2::uvOffsetForMaterialByte9(map_->DAT_003556f4_uvAnimation, 1);
      g_shine.track1U = track1.u * 256.0f;
      g_shine.track1V = track1.v * 256.0f;
    }
    if (const auto &mapSlots = mapSlotTextureIds(); mapSlots.size() > 9)
    {
      g_shine.slot9Texture = mapSlots[9];
    }
    g_gleamProbes = gleamProbeSink_;
    // A fly frame is not a game frame, so it is not measured. With the inset
    // up, the game pass that precedes it is.
    g_renderStats = flying ? nullptr : renderStatsSink_;
    entityDrawProbes_.clear();
    g_entityDrawProbes = &entityDrawProbes_;
    g_currentDrawProbe = nullptr;
    g_mapBlendDisabled = mapBlendDisabled_;
    g_mapBaseSlotOnly = mapBaseSlotOnly_;
    g_entityBoundTextureOnly = entityBoundTextureOnly_;
    g_clutBankTexture = [this](int slot, int bank) { return clutBankTexture(slot, bank); };
    if (g_gleamProbes != nullptr)
    {
      g_gleamProbes->clear();
    }
    if (g_renderStats != nullptr)
    {
      ++g_renderStats->frames;
    }

    // The ported camera works in game space; the free viewer still works in
    // the viewer space this file has always used, so only one of the two
    // paths applies the axis remap.
    const bool useOriginalCamera = leadPlayerView_.has_value() && renderCamera_.has_value();
    // `flying` (F1) draws the same world through the fly camera's matrices
    // instead, over the whole window, and leaves out what only makes sense
    // over the game's own picture: the fog, the smear, the bars, the fade.

    // The original's projection is fixed, so the window has to adapt to it
    // rather than the other way round: fit a 4:3 box inside the window and put
    // bars in whatever is left. Restored to the full window before the HUD,
    // which is screen-space and belongs to the harness rather than the game.
    if (flying)
    {
      glViewport(0, 0, framebufferWidth, framebufferHeight);
    }
    else if (useOriginalCamera)
    {
      const ViewportRect view = gameViewportRect(framebufferWidth, framebufferHeight);
      const int viewX = view.x;
      const int viewY = view.y;
      const int viewWidth = view.width;
      const int viewHeight = view.height;
      glViewport(viewX, viewY, viewWidth, viewHeight);

      // Clear the 3D area to DAT_00355674, not to the window's near-black. It
      // is a separate global from the fog colour, though most scenes give both
      // the same value: anything else shows as a seam where the fog saturates
      // at the draw distance. Leaving it near-black is also what once made the
      // fog look thin.
      //
      // Scissored so the letterbox bars stay the window's own colour; they are
      // outside the game's 4:3 image and were never part of the frame.
      glEnable(GL_SCISSOR_TEST);
      glScissor(viewX, viewY, viewWidth, viewHeight);
      glClearColor(static_cast<float>((clearColourPacked_ >> 16) & 0xFF) / 255.0f,
                   static_cast<float>((clearColourPacked_ >> 8) & 0xFF) / 255.0f,
                   static_cast<float>(clearColourPacked_ & 0xFF) / 255.0f, 1.0f);
      glClear(GL_COLOR_BUFFER_BIT);
      glDisable(GL_SCISSOR_TEST);
    }

    float renderCameraDistance = cameraDistance_;
    std::array<float, 16> backgroundProjection{};
    if (useOriginalCamera)
    {
      renderCameraDistance = viewerDistance(toViewerSpace(followCameraPose_.eye),
                                            toViewerSpace(followCameraPose_.target));
    }
    if (flying)
    {
      const auto camera = flyCamera_.glCamera(framebufferWidth, framebufferHeight, kFlyCameraNearPlane,
                                              kFlyCameraFarPlane);
      glMatrixMode(GL_PROJECTION);
      glLoadMatrixf(camera.projection.data());
      glMatrixMode(GL_MODELVIEW);
      glLoadMatrixf(camera.modelView.data());
      backgroundProjection = flyCamera_.glCamera(framebufferWidth, framebufferHeight,
                                                 kFlyCameraNearPlane, kBackgroundFarPlane)
                                 .projection;
      // So a click aims through the fly camera.
      probeModelView_ = camera.modelView;
      probeProjection_ = camera.projection;
      probeMatricesValid_ = true;
    }
    else if (useOriginalCamera)
    {
      const auto camera = orphen::ported::render::glCameraFor(*renderCamera_,
                                                              framebufferWidth,
                                                              framebufferHeight,
                                                              orphen::ported::render::constants::kGeometryNearClip,
                                                              drawDistance_ + kFarPlaneMargin);
      glMatrixMode(GL_PROJECTION);
      glLoadMatrixf(camera.projection.data());
      glMatrixMode(GL_MODELVIEW);
      glLoadMatrixf(camera.modelView.data());

      // The same camera with the far plane pushed past any background model.
      // See drawBackgroundQuads.
      backgroundProjection = orphen::ported::render::glCameraFor(
                                 *renderCamera_, framebufferWidth, framebufferHeight,
                                 orphen::ported::render::constants::kGeometryNearClip,
                                 kBackgroundFarPlane)
                                 .projection;

      // Keep the copies we just uploaded rather than reading them back. A
      // glGetFloatv is a sync point -- the driver has to finish everything
      // queued before it can answer -- and the pair below measured 7.05 ms per
      // frame, 42% of the whole frame, on a scene that draws 13k triangles.
      // Nothing was learned for it: these are exactly the matrices glCameraFor
      // just returned.
      probeModelView_ = camera.modelView;
      probeProjection_ = camera.projection;
      probeMatricesValid_ = true;
    }
    else
    {
      setPerspective(framebufferWidth, framebufferHeight, 60.0f, cameraDistance_ * 8.0f);
      applyCamera(cameraTarget_, cameraDistance_, cameraYawDegrees_, cameraPitchDegrees_);

      // The free viewer builds its matrices through glFrustum and glRotatef, so
      // there is no CPU-side copy to keep and the readback stays. It costs the
      // same sync, but this path has no game camera to be fast for.
      PhaseTimer timer(g_renderStats != nullptr ? &g_renderStats->matrixReadMicros : nullptr);
      glGetFloatv(GL_MODELVIEW_MATRIX, probeModelView_.data());
      glGetFloatv(GL_PROJECTION_MATRIX, probeProjection_.data());
      probeMatricesValid_ = true;
    }

    // Snapshot what the frame is actually being drawn with, so probeAt can
    // build its ray from the same matrices instead of a reconstruction.
    glEnable(GL_DEPTH_TEST);
    // TEST_1 is 0x5000d, ZTST GEQUAL, on every depth-tested draw in the game.
    glDepthFunc(GL_LEQUAL);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glPolygonMode(GL_FRONT_AND_BACK, wireframe_ ? GL_LINE : GL_FILL);

    // Backface culling is what makes a wall single-sided, and with the fade it
    // is why the camera outside a room sees through it. The GS has no culling
    // hardware -- the original does this in the VU1 microprogram at 0xE0 --
    // but the winding is fully determined by the corner order FUN_0022c6e8
    // uses, so GL can reproduce it. The free viewer keeps culling off so map
    // inspection still shows both sides.
    if (useOriginalCamera && !wireframe_)
    {
      glEnable(GL_CULL_FACE);
      glCullFace(GL_BACK);
      glFrontFace(GL_CCW);
    }
    else
    {
      glDisable(GL_CULL_FACE);
    }

    // The fog is a function of distance from the game camera's eye, and from
    // anywhere else it only hides the scene the fly camera is there to see.
    applyFogState(useOriginalCamera && !flying);

    if (g_renderStats != nullptr)
    {
      g_renderStats->prologueMicros += static_cast<std::uint64_t>(
          std::chrono::duration_cast<std::chrono::microseconds>(
              std::chrono::steady_clock::now() - prologueStart)
              .count());
    }

    // Sorted here rather than on the simulation step, because unlike the map's
    // fade byte nothing about it is per-frame state -- it is a pure function of
    // the camera and the entity positions, and it must not run headless.
    // The fly camera sorts from its own eye: the game camera's order puts far
    // surfaces over near blended ones as soon as the two part.
    std::vector<orphen::ported::render::EntityDrawItem> entityDrawList;
    std::optional<orphen::ported::render::ViewProjection> sortCamera = renderCamera_;
    if (flying && sortCamera.has_value())
    {
      sortCamera->view = flyCamera_.view();
    }
    if (sortCamera.has_value() && !sceneObjectViews_.empty())
    {
      PhaseTimer timer(g_renderStats != nullptr ? &g_renderStats->entityListMicros : nullptr);
      entityDrawList = orphen::ported::render::FUN_0020eec0_buildEntityDrawList(sceneObjectViews_,
                                                                                *sortCamera);
    }

    // FUN_002020A8's passes cut the world into depth ranges, and the sprites
    // behind each go down before it. Whatever is nearer than the last pass is
    // drawn after the map.
    int nextSpriteBucket = std::numeric_limits<int>::min();
    if (!useOriginalCamera)
    {
      drawGrid(renderCameraDistance);
    }
    if (map_.has_value())
    {
      if (useOriginalCamera)
      {
        // The two are interleaved by depth bucket, so the map's own cost is the
        // span minus whatever the entity timer collected inside it.
        const std::uint64_t entityBefore =
            g_renderStats != nullptr ? g_renderStats->entityDrawMicros : 0;
        const auto spanStart = std::chrono::steady_clock::now();

        // FUN_002239C8's draw block ends with FUN_0020C290, but its packets go
        // into a bucket at the far end of the display list, so the GS sees the
        // backdrop before anything else. Here that is simply "draw it first".
        drawBackgroundQuads(backgroundQuads_, mapSlotTextureIds(), backgroundProjection);

        // FUN_002025E0's sun disc, bucket 2. FUN_002000C0 submits it after
        // FUN_002239C8, so it draws before the underlay below; the map then
        // covers it, which is the whole of its occlusion.
        if (lensFlare_.sun.has_value() && !flying)
        {
          drawGameViewHudQuads({*lensFlare_.sun}, framebufferWidth, framebufferHeight);
        }

        // Bucket 2, between the backdrop and the map. See setWorldUnderlayAlpha.
        // A full-screen quad, so it belongs to the game's picture only.
        if (!flying)
        {
          drawWorldUnderlay(0, static_cast<float>(worldUnderlayAlpha_) / 255.0f);
          drawWorldUnderlay(summonVeilRgb_, static_cast<float>(summonVeilAlpha_) / 128.0f);
        }

        // The blur is of the game's picture, from the game's camera.
        std::vector<orphen::ported::render::DepthBlurPass> depthBlurPasses;
        if (!flying && !wireframe_ && !depthBlurDisabled_)
        {
          depthBlurPasses =
              orphen::ported::render::FUN_002000c0_depthBlurPasses(depthBlurLevel_, *renderCamera_);
        }
        const ViewportRect blurView = gameViewportRect(framebufferWidth, framebufferHeight);
        const auto drawDepthBlur = [&](const orphen::ported::render::DepthBlurPass &pass) {
          drawSpriteQuads(nullptr, nextSpriteBucket, pass.depthBucket - 1);
          nextSpriteBucket = pass.depthBucket;
          drawDepthBlurPass(pass, blurView);
        };

        // From the fly camera the game's list still decides what is drawn by
        // default, so walking out of the frustum shows what the visibility
        // pass threw away. F3 swaps in the whole map.
        std::vector<orphen::ported::render::MapDrawItem> flyDrawList;
        if (flying)
        {
          flyDrawList = orphen::ported::render::resortDrawListFor(*map_, flyViewMapDrawList(), *sortCamera);
        }
        drawMap(*map_, mapSlotTextureIds(), flying ? flyDrawList : mapDrawList_,
                useOriginalCamera && !wireframe_, sceneObjectViews_, entityDrawList, slotTextureIds_,
                depthBlurPasses, drawDepthBlur);

        if (g_renderStats != nullptr)
        {
          const auto spanMicros = static_cast<std::uint64_t>(
              std::chrono::duration_cast<std::chrono::microseconds>(
                  std::chrono::steady_clock::now() - spanStart)
                  .count());
          const std::uint64_t entitySpan = g_renderStats->entityDrawMicros - entityBefore;
          g_renderStats->mapDrawMicros += spanMicros > entitySpan ? spanMicros - entitySpan : 0;
        }
      }
      else
      {
        // The free viewer has no depth-sorted list to merge into, so models go
        // out unsorted after the map and lean on the depth buffer.
        drawMapUnsorted(*map_, mapSlotTextureIds());
        drawObjectModels(sceneObjectViews_, slotTextureIds_);
      }
    }
    // FUN_0020f3e0 runs after FUN_0020c5a8's pass, on the entities it refused.
    // The quads are in the game camera's view space; from the fly camera they
    // go back to the world through it first.
    if (flying && renderCamera_.has_value())
    {
      const auto spriteModelView = flyCamera_.viewFrom(renderCamera_->view);
      drawSpriteQuads(spriteModelView.element.data(), nextSpriteBucket, std::numeric_limits<int>::max());
    }
    else
    {
      drawSpriteQuads(nullptr, nextSpriteBucket, std::numeric_limits<int>::max());
    }

    // Buckets 0x1004 and 0x1005, which sort *under* the smear and the fade:
    // the Equip screen's bars, then the models FUN_0020EEC0 put in 0x1005
    // (+0x08 bit 0x40), then that bucket's sprites. Within 0x1005 the models
    // go first because FUN_0020C5A8 submits after FUN_0022E910 and a bucket is
    // drawn head-first.
    //
    // From the fly camera only the models: they sit in the world, in front of
    // the game camera, so the fly view sees them where they are -- the title
    // logo, the Equip ring. The sprites, the pips and the text below are drawn
    // flat to the screen, which the inset already shows.
    {
      constexpr int kOverlay = orphen::ported::render::entityDraw::kOverlayBucket;
      const bool anyOverlayModel =
          std::any_of(entityDrawList.begin(), entityDrawList.end(),
                      [](const auto &item) { return item.depthBucket == kOverlay; });
      const bool anyLowSprite =
          !flying && std::any_of(dialogueSprites_.begin(), dialogueSprites_.end(),
                                 [](const auto &sprite) { return sprite.sortBucket <= kOverlay; });
      if (anyOverlayModel || anyLowSprite)
      {
        GLint worldViewport[4] = {0, 0, 0, 0};
        glGetIntegerv(GL_VIEWPORT, worldViewport);
        // Still inside the world pass's state: the sprites are y-flipped quads
        // and would be culled, and must not be lit.
        const auto spritesInBuckets = [&](int first, int last) {
          if (flying)
          {
            return;
          }
          const GLboolean cullWasEnabled = glIsEnabled(GL_CULL_FACE);
          const GLboolean lightingWasEnabled = glIsEnabled(GL_LIGHTING);
          glDisable(GL_CULL_FACE);
          glDisable(GL_LIGHTING);
          glViewport(0, 0, framebufferWidth, framebufferHeight);
          drawDialogueSprites(framebufferWidth, framebufferHeight, first, last);
          glViewport(worldViewport[0], worldViewport[1], worldViewport[2], worldViewport[3]);
          if (cullWasEnabled == GL_TRUE)
          {
            glEnable(GL_CULL_FACE);
          }
          if (lightingWasEnabled == GL_TRUE)
          {
            glEnable(GL_LIGHTING);
          }
        };
        spritesInBuckets(0, kOverlay - 1);
        // FUN_00200CE0, every frame from FUN_002000C0, links a TEST_1 = 0x3000d
        // (ZTE off) and ZBUF_1 = 0x13a00008c packet at the head of bucket 0x1004
        // and puts 0x5000d back at bucket 0x100A, so nothing in between is depth
        // tested. A GS dump of the battle logo (type 0x49) shows its 315 draws
        // under 0x3000d; drawn with the world's depth test, s14_e001's ceiling
        // beams cut through the letters.
        const GLboolean depthTestWasEnabled = glIsEnabled(GL_DEPTH_TEST);
        glDisable(GL_DEPTH_TEST);
        for (const auto &item : entityDrawList)
        {
          if (item.depthBucket == kOverlay)
          {
            drawObjectModel(sceneObjectViews_[item.viewIndex], slotTextureIds_);
          }
        }
        if (depthTestWasEnabled == GL_TRUE)
        {
          glEnable(GL_DEPTH_TEST);
        }
        spritesInBuckets(kOverlay, kOverlay);
      }
    }

    glDisable(GL_FOG);
    glDisable(GL_CULL_FACE);
    if (debugOverlayVisible_)
    {
      PhaseTimer timer(g_renderStats != nullptr ? &g_renderStats->overlayMicros : nullptr);
      if (map_.has_value() && !climbGraph_.empty())
      {
        drawClimbFaces(*map_, climbGraph_, leadPlayerView_.has_value() ? leadPlayerView_->climbFace : -1);
      }
      if (leadPlayerView_.has_value())
      {
        drawLeadPlayer(*leadPlayerView_);
      }
      if (!sceneObjectViews_.empty())
      {
        glEnable(GL_DEPTH_TEST);
        drawSceneObjects(sceneObjectViews_);
      }
      drawHitBoxes(sceneObjectViews_);

      glDisable(GL_DEPTH_TEST);
      drawOriginAxisIndicator(renderCameraDistance);
      glEnable(GL_DEPTH_TEST);
    }

    // The game camera as seen from the fly camera, out to the draw distance.
    if (flying && renderCamera_.has_value())
    {
      drawCameraFrustumGizmo(*renderCamera_, drawDistance_);
    }
    if (flying && map_.has_value())
    {
      if (hoveredMapPrimitive_.has_value() && hoveredMapPrimitive_ != selectedMapPrimitive_)
      {
        drawMapPrimitiveHighlight(*map_, *hoveredMapPrimitive_, false);
      }
      if (selectedMapPrimitive_.has_value())
      {
        drawMapPrimitiveHighlight(*map_, *selectedMapPrimitive_, true);
      }
    }
    if (flying && selectedEntitySlot_.has_value())
    {
      for (const auto &entry : entityTree_)
      {
        if (entry.slot == *selectedEntitySlot_)
        {
          drawEntityHighlight(entry.origin, entry.radius, entry.height);
        }
      }
    }

    glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);

    glViewport(0, 0, framebufferWidth, framebufferHeight);

    // The 4:3 box the game's picture occupies. Both halves of the smear work in
    // it: the quad is drawn inside it and the next frame's source is copied out
    // of it.
    const ViewportRect gameView =
        useOriginalCamera && !flying ? gameViewportRect(framebufferWidth, framebufferHeight)
                                     : ViewportRect{0, 0, framebufferWidth, framebufferHeight};

    // FUN_00201a38, sort bucket 0x1006: over the world, under the bars and the
    // fade below.
    if (!flying)
    {
      drawFrameFeedbackQuad(gameView);
    }

    // FUN_0022EB00's pips, FUN_00207DE8(0x1006): the smear's bucket, so under
    // the letterbox bars and the fade (0x1007) and every glyph of text
    // (0x1009). The smear is submitted later in the frame and so drawn first.
    if (!hudQuads_.empty() && !flying)
    {
      drawHudQuads(hudQuads_, framebufferWidth, framebufferHeight);
    }

    // FUN_00202ff8's layers, bucket 0x1007. FUN_002239c8 has already put the
    // fade and the bars in that bucket by the time FUN_002000c0 reaches these,
    // and a bucket draws last-in first, so they go down before both.
    if (!screenLayerQuads_.empty() && !flying)
    {
      drawHudQuads(screenLayerQuads_, framebufferWidth, framebufferHeight);
    }

    // FUN_002025E0's white wash: FUN_0025D0E0(alpha << 24 | 0xFFFFFF, 1),
    // bucket 0x1007. Submitted after the bars and the fade and before
    // FUN_00202FF8's layers, so it draws between them.
    if (lensFlare_.washAlpha.has_value() && !flying)
    {
      drawScreenOverlayQuad(gameView, 0x00FFFFFFu, *lensFlare_.washAlpha);
    }

    // FUN_0025cfb8's bars. They and the fade share GS sort bucket 0x1007, and
    // both FUN_002239c8 and FUN_00224320 submit the fade first -- insertion is
    // LIFO within a bucket, so the bars are the earlier draw and the fade tints
    // them. Every text overlay is bucket 0x1009 and lands on top of both.
    if (!flying)
    {
      drawLetterboxBars(framebufferWidth, framebufferHeight);
    }

    if (screenFadeAlpha_ != 0 && !flying)
    {
      // FUN_0025d0e0's quad. It covers the scene, so it goes down before the
      // debug overlays -- the original's debug text is drawn by FUN_00268270
      // after the fade for the same reason.
      drawScreenOverlayQuad(gameView, screenFadeRgb_, screenFadeAlpha_);
    }

    // FUN_002025E0's rings, bucket 0x1009 with the text. FUN_002000C0 reaches
    // the flare after FUN_002239C8 has queued the dialogue glyphs, and a bucket
    // draws last-in first, so the rings go under them.
    if (!lensFlare_.rings.empty() && !flying)
    {
      drawGameViewHudQuads(lensFlare_.rings, framebufferWidth, framebufferHeight);
    }

    if (!dialogueSprites_.empty() && !flying)
    {
      drawDialogueSprites(framebufferWidth, framebufferHeight,
                          orphen::ported::render::entityDraw::kOverlayBucket + 1, 0x7FFFFFFF);
    }

    // The game's picture is finished here, so this is the frame the next one
    // samples: world, smear, bars, fade and subtitles, and nothing from the
    // harness. On the console the buffer would also hold FUN_00268270's debug
    // text, but the port's overlays are the harness's own and would smear a HUD
    // the game never drew.
    //
    // Note the ordering: the capture happens *after* this frame's own quad, so
    // each frame samples a picture that already contains the last blend. That
    // compounding is the effect -- capture before the quad and it degrades to a
    // one-frame ghost.
    //
    // Unconditional, not gated on the effect being up. The console always has
    // the other framebuffer sitting there, so the frame a script arms the smear
    // on already has its source; gating the copy on the quad would leave that
    // first frame with nothing to sample, or worse, with whatever the last
    // burst left in the texture.
    //
    // Not from the fly camera: the texture keeps the last game frame, so the
    // first frame back from F1 samples the picture it would have.
    if (!flying)
    {
      captureFrameFeedbackSource(gameView);
    }

    // FUN_002025E0 reads this same finished picture back at the start of the
    // next frame -- the field the player is looking at.
    if (!flying)
    {
      sampleLensFlare(gameView);
    }

    {
      PhaseTimer timer(g_renderStats != nullptr ? &g_renderStats->hudMicros : nullptr);
      // FUN_00268270's output, in the original's own corner of the screen. The
      // glyphs are laid out and drained on the simulation step either way, so
      // 'H' only decides whether they reach a pixel -- nothing the game can see
      // moves with it.
      //
      // The atlas is texture slot 0x30, already resident and already uploaded
      // by ensureSlotTexturesUploaded -- FUN_00221fd8 binds it at boot and the
      // model store reproduces that bind.
      const DebugFont font = debugFont();
      const GLuint fontTexture = font.texture;
      const int fontWidth = font.width;
      const int fontHeight = font.height;
      if (originalDebugTextVisible_)
      {
        const ScreenFit fit = originalScreenFit(framebufferWidth, framebufferHeight);
        debugText_.drawOriginalOverlay(
            framebufferWidth, framebufferHeight, fit.offsetX, fit.offsetY, fit.scaleX, fit.scaleY,
            originalDebugGlyphs_, fontTexture, fontWidth, fontHeight);
      }
      if (!flying && waitMarkers_.enabled)
      {
        // --wait-markers. PC-only: one row per kind of cutscene wait, its
        // square lit while that wait is what is holding the scene.
        using namespace panel;
        struct Row
        {
          bool lit;
          std::string text;
          float red, green, blue;
        };
        std::string timerText = "TIMER 25CE30";
        bool timerLit = false;
        for (std::size_t channel = 0; channel < waitMarkers_.timerFramesLeft.size(); ++channel)
        {
          if (waitMarkers_.timerFramesLeft[channel] != 0)
          {
            timerLit = true;
            timerText += " C" + std::to_string(channel) + ":" +
                         std::to_string(waitMarkers_.timerFramesLeft[channel]);
          }
        }
        std::string holdText = "HOLD  0x0C";
        if (waitMarkers_.holdTicks > 0)
        {
          holdText += " " + std::to_string((waitMarkers_.holdTicks + 0x1F) / 0x20);
        }
        const Row rows[] = {
            {waitMarkers_.voice, "VOICE 0x1A", 0.2f, 0.9f, 0.3f},
            {waitMarkers_.holdTicks > 0, holdText, 1.0f, 0.75f, 0.1f},
            {timerLit, timerText, 0.3f, 0.6f, 1.0f},
        };

        const float scale = scaleFor(framebufferHeight);
        const int columns = 32;
        const int square = kRowPitch - 6;
        const float left = static_cast<float>(kMargin);
        const float top = static_cast<float>(kMargin);
        const float width = static_cast<float>(square + 6 + columns * kAdvance + 2 * kPadding);
        const float height = static_cast<float>(3 * kRowPitch + 2 * kPadding);
        {
          OverlayState state(framebufferWidth, framebufferHeight);
          fillPanel(scale, left, top, width, height);
          for (int index = 0; index < 3; ++index)
          {
            const Row &row = rows[index];
            const float rowTop = top + kPadding + index * kRowPitch + 3;
            if (row.lit)
            {
              fillRect(scale, left + kPadding, rowTop, square, square, row.red, row.green, row.blue, 1.0f);
            }
            else
            {
              strokeRect(scale, left + kPadding, rowTop, square, square, 0.4f, 0.4f, 0.4f, 1.0f);
            }
          }
        }
        for (int index = 0; index < 3; ++index)
        {
          const Row &row = rows[index];
          std::vector<orphen::ported::debug::DebugGlyph> glyphs;
          appendText(glyphs, row.text, static_cast<int>(left) + kPadding + square + 6,
                     static_cast<int>(top) + kPadding + index * kRowPitch, columns);
          const float shade = row.lit ? 1.0f : 0.45f;
          drawGlyphs(debugText_, font, framebufferWidth, framebufferHeight, scale, glyphs, shade, shade, shade);
        }
      }
      if (flying)
      {
        // The harness's own, in a panel like the tree's, bottom left.
        std::ostringstream status;
        status << "FLY CAMERA  " << (flyCameraWholeMap_ ? "WHOLE MAP" : "GAME DRAW LIST") << "  SPEED "
               << std::fixed << std::setprecision(1) << flyCamera_.speed();
        drawHelpPanel(debugText_, font, framebufferWidth, framebufferHeight,
                      {status.str(), "RMB LOOK  LMB PICK  WASD QE  WHEEL SPEED",
                       "F2 SNAP  F3 MAP  F4 INSET  F5 TREE"});
        if (entityTreeVisible_ && !entityTree_.empty())
        {
          drawEntityTree(debugText_, font, framebufferWidth, framebufferHeight,
                         entityTreeLayout(framebufferWidth, framebufferHeight), entityTree_,
                         selectedEntitySlot_.value_or(static_cast<std::size_t>(-1)), entityTreeHoveredRow_);
        }
      }
    }

    if (g_renderStats != nullptr)
    {
      // Immediate mode only queues; the driver translates and submits later, so
      // without this the cost of a draw shows up in whatever call the queue
      // fills on -- which is why the phase timings summed to a third of the
      // measured render time before this existed.
      PhaseTimer timer(&g_renderStats->gpuDrainMicros);
      glFinish();
    }

    g_renderStats = nullptr;
    g_entityDrawProbes = nullptr;
    g_currentDrawProbe = nullptr;
  }

  // ------------------------------------------------------- the object gallery
  //
  // PC-only: the shelf runtime/object_gallery.* builds, on an empty floor. The
  // models go through drawObjectModel exactly as the scene's do -- the same
  // per-pass texture choice, blend modes, cutout discard and lighting model --
  // so what is on the shelf is what the game would draw. What the gallery
  // supplies is everything around them: the camera, the floor, and a light.

  namespace
  {
    // One directional light from over the camera's left shoulder and a flat
    // ambient, in the microprogram's byte units. A face square to the light
    // comes out at (ambient + light) / 256 = 1.0 of its vertex colour, the
    // brightest an ordinary field scene gets; the far side keeps about a third.
    // Not any scene's values: the gallery's own, so a model reads the same
    // whichever scene it was opened from.
    const orphen::ported::render::SceneLighting &galleryLighting()
    {
      static const orphen::ported::render::SceneLighting lighting = [] {
        orphen::ported::render::SceneLighting block;
        block.active = true;
        const float x = -0.45f;
        const float y = -0.6f;
        const float z = 0.66f;
        const float length = std::sqrt(x * x + y * y + z * z);
        block.lightDirection[0] = {x / length, y / length, z / length};
        for (int channel = 0; channel < 3; ++channel)
        {
          block.lightColour[0][channel] = 168.0f;
          block.ambient[channel] = 88.0f;
        }
        return block;
      }();
      return lighting;
    }

    unsigned int uploadGalleryRgba(int width, int height, const std::uint8_t *pixels)
    {
      GLuint textureId = 0;
      glGenTextures(1, &textureId);
      glBindTexture(GL_TEXTURE_2D, textureId);
      glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
      // The same sampler ensureSlotTexturesUploaded gives the scene's slots:
      // bilinear, no mipmaps, wrapping.
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
      glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
      return textureId;
    }
  } // namespace

  void MapViewer::releaseGalleryTextures() const
  {
    if (!gallerySlotTextureIds_.empty())
    {
      glDeleteTextures(static_cast<GLsizei>(gallerySlotTextureIds_.size()), gallerySlotTextureIds_.data());
      gallerySlotTextureIds_.clear();
    }
    for (const auto &entry : galleryClutBankTextureIds_)
    {
      const GLuint id = entry.second;
      glDeleteTextures(1, &id);
    }
    galleryClutBankTextureIds_.clear();
  }

  // The gallery's cache is a different object from the scene's, with its own
  // generation count, so it gets its own set of GL textures rather than
  // sharing slotTextureIds_ -- going back to the scene must not re-upload it.
  void MapViewer::ensureGalleryTexturesUploaded() const
  {
    const std::uint64_t generation = galleryTextures_ != nullptr ? galleryTextures_->generation() : 0;
    if (!galleryTexturesDirty_ && generation == galleryUploadedGeneration_)
    {
      return;
    }
    galleryTexturesDirty_ = false;
    galleryUploadedGeneration_ = generation;
    releaseGalleryTextures();
    if (galleryTextures_ == nullptr)
    {
      return;
    }
    gallerySlotTextureIds_.assign(orphen::ported::resource::kTextureSlotCount, 0);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    for (std::size_t slot = 0; slot < orphen::ported::resource::kTextureSlotCount; ++slot)
    {
      const auto &texture = galleryTextures_->slot(slot).texture;
      if (texture.rgbaPixels.empty())
      {
        continue;
      }
      gallerySlotTextureIds_[slot] = uploadGalleryRgba(texture.width, texture.height, texture.rgbaPixels.data());
    }
    glBindTexture(GL_TEXTURE_2D, 0);
  }

  // clutBankTexture, against the gallery's cache.
  unsigned int MapViewer::galleryClutBankTexture(int slot, int bank) const
  {
    if (galleryTextures_ == nullptr || slot < 0 || bank < 0 || bank >= orphen::ported::resource::kClutBankCount ||
        static_cast<std::size_t>(slot) >= orphen::ported::resource::kTextureSlotCount)
    {
      return 0;
    }
    const unsigned int key = (static_cast<unsigned int>(slot) << 8) | static_cast<unsigned int>(bank);
    const auto existing = galleryClutBankTextureIds_.find(key);
    if (existing != galleryClutBankTextureIds_.end())
    {
      return existing->second;
    }
    const auto &texture = galleryTextures_->slot(static_cast<std::size_t>(slot)).texture;
    const std::vector<std::uint8_t> pixels = texture.clutBankPixels(bank);
    const unsigned int id = pixels.empty() ? 0u : uploadGalleryRgba(texture.width, texture.height, pixels.data());
    galleryClutBankTextureIds_.emplace(key, id);
    return id;
  }

  int MapViewer::galleryPanelWidthPixels() const
  {
    int width = 0;
    for (const auto &open : toolPanels(lastFramebufferWidth_, lastFramebufferHeight_))
    {
      if (open.kind == ToolPanelKind::Gallery)
      {
        const auto box = open.panel.box();
        width = static_cast<int>((box.left + box.width + panel::kMargin) * open.panel.scale());
      }
    }
    return std::clamp(width, 0, lastFramebufferWidth_ / 2);
  }

  void MapViewer::renderGalleryPass(int framebufferWidth, int framebufferHeight) const
  {
    ensureSlotTexturesUploaded(); // the debug font lives in the scene's slot 0x30
    ensureGalleryTexturesUploaded();
    lastFramebufferWidth_ = framebufferWidth;
    lastFramebufferHeight_ = framebufferHeight;

    glViewport(0, 0, framebufferWidth, framebufferHeight);
    glClearColor(0.20f, 0.21f, 0.23f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

    // The shelf gets the window right of the panel, so what is framed sits in
    // the middle of what can be seen rather than half under the panel.
    const int viewLeft = galleryPanelWidthPixels();
    const int viewWidth = framebufferWidth - viewLeft;
    glViewport(viewLeft, 0, viewWidth, framebufferHeight);

    const auto camera = galleryCamera_.glCamera(viewWidth, framebufferHeight, 0.05f, 1000.0f);
    glMatrixMode(GL_PROJECTION);
    glLoadMatrixf(camera.projection.data());
    glMatrixMode(GL_MODELVIEW);
    glLoadMatrixf(camera.modelView.data());
    probeModelView_ = camera.modelView;
    probeProjection_ = camera.projection;
    probeMatricesValid_ = true;

    // The render globals renderPass sets, set for a world with no map, no fog,
    // no framebuffer capture and no dynamic lights.
    g_sceneLighting = &galleryLighting();
    g_vertexFog.active = false;
    glDisable(GL_FOG);
    g_framebufferSlot = FramebufferSlotSource{};
    g_shine = ShinePass{};
    g_gleamProbes = nullptr;
    g_renderStats = nullptr;
    g_entityDrawProbes = nullptr;
    g_currentDrawProbe = nullptr;
    g_mapBlendDisabled = false;
    g_mapBaseSlotOnly = false;
    g_entityBoundTextureOnly = entityBoundTextureOnly_;
    g_clutBankTexture = [this](int slot, int bank) { return galleryClutBankTexture(slot, bank); };

    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LEQUAL);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glDisable(GL_TEXTURE_2D);

    // The floor: a grid under the shelf, a metre to a line, brighter on the
    // world axes.
    float minX = -2.0f, maxX = 2.0f, minY = -2.0f, maxY = 2.0f;
    for (const auto &item : galleryView_.items)
    {
      minX = std::min(minX, item.centre.x - item.radius - 2.0f);
      maxX = std::max(maxX, item.centre.x + item.radius + 2.0f);
      minY = std::min(minY, item.centre.y - item.radius - 2.0f);
      maxY = std::max(maxY, item.centre.y + item.radius + 2.0f);
    }
    minX = std::floor(minX);
    maxX = std::ceil(maxX);
    minY = std::floor(minY);
    maxY = std::ceil(maxY);
    glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
    glDepthMask(GL_FALSE);
    glLineWidth(1.0f);
    glBegin(GL_LINES);
    const auto floorLine = [](const orphen::ported::psm2::Vec3 &from, const orphen::ported::psm2::Vec3 &to,
                              bool axis) {
      glColor4f(0.42f, 0.44f, 0.48f, axis ? 0.9f : 0.4f);
      const auto a = toViewerSpace(from);
      const auto b = toViewerSpace(to);
      glVertex3f(a.x, a.y, a.z);
      glVertex3f(b.x, b.y, b.z);
    };
    for (float x = minX; x <= maxX + 0.001f; x += 1.0f)
    {
      floorLine({x, minY, 0.0f}, {x, maxY, 0.0f}, std::fabs(x) < 0.001f);
    }
    for (float y = minY; y <= maxY + 0.001f; y += 1.0f)
    {
      floorLine({minX, y, 0.0f}, {maxX, y, 0.0f}, std::fabs(y) < 0.001f);
    }
    glEnd();
    glDepthMask(GL_TRUE);

    // Back to front from the camera, so one item's blended passes land over
    // the item behind it; within an item drawObjectModel keeps the model's own
    // pass order, as the game does.
    std::vector<std::size_t> order(galleryObjects_.size());
    for (std::size_t index = 0; index < order.size(); ++index)
    {
      order[index] = index;
    }
    const auto eye = galleryCamera_.eye();
    const auto distanceSquared = [&](std::size_t index) {
      const auto &origin = galleryObjects_[index].worldOrigin;
      const float dx = origin.x - eye.x;
      const float dy = origin.y - eye.y;
      const float dz = origin.z - eye.z;
      return dx * dx + dy * dy + dz * dz;
    };
    std::stable_sort(order.begin(), order.end(),
                     [&](std::size_t a, std::size_t b) { return distanceSquared(a) > distanceSquared(b); });

    glPolygonMode(GL_FRONT_AND_BACK, wireframe_ ? GL_LINE : GL_FILL);
    if (!wireframe_)
    {
      glEnable(GL_CULL_FACE);
      glCullFace(GL_BACK);
      glFrontFace(GL_CCW);
    }
    for (const std::size_t index : order)
    {
      const auto &object = galleryObjects_[index];
      if (object.model != nullptr)
      {
        drawObjectModel(object, gallerySlotTextureIds_);
      }
    }
    glDisable(GL_CULL_FACE);
    glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);

    // Labels over everything, the selected one in the fly view's yellow. Up
    // close only that one: the shelf's big props sit behind whatever is framed,
    // and their labels are sized for them, not for it.
    glDisable(GL_TEXTURE_2D);
    glDisable(GL_DEPTH_TEST);
    glLineWidth(1.5f);
    for (std::size_t index = 0; index < galleryView_.items.size(); ++index)
    {
      const auto &item = galleryView_.items[index];
      const bool selected = static_cast<int>(index) == galleryView_.selected;
      if (!selected && !galleryShowingAll_)
      {
        continue;
      }
      char label[64];
      std::snprintf(label, sizeof(label), "%04X %s", static_cast<unsigned>(item.typeId) & 0xFFFFu,
                    item.name.c_str());
      std::string text = label;
      for (char &c : text)
      {
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
      }
      if (selected)
      {
        glColor3f(1.0f, 0.86f, 0.25f);
      }
      else
      {
        glColor3f(0.78f, 0.8f, 0.84f);
      }
      const float glyph = std::clamp(item.radius * 0.05f, 0.035f, 0.4f);
      drawBillboardLabel(text, toViewerSpace(item.labelAt), glyph);
    }
    glLineWidth(1.0f);
    glEnable(GL_DEPTH_TEST);

    g_sceneLighting = nullptr;
    g_clutBankTexture = nullptr;
    // The menus and panels draw over the whole window.
    glViewport(0, 0, framebufferWidth, framebufferHeight);
  }

  orphen::ported::psm2::Psm2RuntimeState *MapViewer::loadedMap()
  {
    return map_.has_value() ? &*map_ : nullptr;
  }

  const orphen::ported::psm2::Psm2RuntimeState *MapViewer::loadedMap() const
  {
    return map_.has_value() ? &*map_ : nullptr;
  }

  const SceneResourceProvider *MapViewer::loadedSceneResources() const
  {
    return sceneResources_.has_value() ? &*sceneResources_ : nullptr;
  }

  void MapViewer::probeAt(int pixelX, int pixelY) const
  {
    if (!probeMatricesValid_)
    {
      std::cout << "[probe] no frame has been drawn yet\n";
      return;
    }
    orphen::ported::psm2::Vec3 origin{};
    orphen::ported::psm2::Vec3 direction{};
    if (!orphen::harness::unprojectPixel(probeModelView_, probeProjection_,
                                         lastFramebufferWidth_, lastFramebufferHeight_, pixelX,
                                         pixelY, origin, direction))
    {
      std::cout << "[probe] could not unproject that pixel\n";
      return;
    }
    const auto hits = orphen::harness::probeEntityRay(sceneObjectViews_, origin, direction);
    orphen::harness::printProbeReport(std::cout, pixelX, pixelY, origin, direction, hits);
  }

} // namespace orphen::harness
