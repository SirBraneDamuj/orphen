#pragma once

#include "harness/disc_resource_loader.h"
#include "ported/resource/texture_slot_cache.h"
#include "harness/scene_resource_provider.h"
#include "harness/debug_text.h"
#include "harness/entity_tree.h"
#include "harness/harness_menu.h"
#include "harness/fly_camera.h"
#include "harness/object_gallery_view.h"
#include "runtime/input_state.h"
#include "ported/camera/original_camera_state.h"
#include "ported/entity/original_climb_graph.h"
#include "ported/psm2/psm2_runtime.h"
#include "ported/render/original_background_model.h"
#include "ported/render/original_hud_quads.h"
#include "ported/render/original_lens_flare.h"
#include "ported/render/original_sprite_pass.h"
#include "ported/render/original_depth_blur.h"
#include "ported/render/original_frame_feedback.h"
#include "ported/render/original_map_visibility.h"
#include "ported/render/original_view_projection.h"
#include "ported/render/scene_lighting.h"
#include "ported/text/original_dialogue_text.h"
#include "runtime/player_view_state.h"
#include "runtime/scene_object_view.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <iosfwd>
#include <string>
#include <utility>
#include <vector>

namespace orphen::harness
{

  // One entry per model drawn while a diagnostic run is collecting. Enough to
  // answer the two questions the specular pass raises without another
  // build-and-look cycle: does a given model reach the pass at all, and are the
  // dot products it computes in range.
  struct GleamProbe
  {
    std::size_t slot = 0;
    std::int32_t typeId = 0;
    std::size_t primitivesTested = 0;  // passed the fogByte / flag gate
    std::size_t cornersEvaluated = 0;
    std::size_t cornersLit = 0;        // produced an opacity above zero
    float maxDot = -2.0f;              // dot(N, H); above 1 means N is not unit
    float maxOpacity = 0.0f;
    float minNormalLength = 0.0f;      // 1.0 unless the bone transform scales
    float maxNormalLength = 0.0f;
  };

  // One entry per PSC3 model the last rendered frame drew, for the snapshot.
  // Records what the draw actually used rather than what the entity asked for,
  // so a model that comes out see-through can be pinned to its fade, its
  // passes' own alpha, or a texture slot holding the wrong (or no) page.
  struct EntityDrawProbe
  {
    std::size_t slot = 0;
    std::int32_t typeId = 0;
    float fadeAlpha = 1.0f;          // g_entityFadeAlpha, from +0x134
    int boundSlot = -1;              // SceneObjectView::textureSlot
    std::uint32_t boundResidentId = 0; // DAT_003429a8[boundSlot]
    bool boundTextureUploaded = false;
    std::size_t passes = 0;
    std::size_t blendedPasses = 0;
    std::size_t untexturedPasses = 0;
    std::size_t missingTexturePasses = 0; // textured pass drawn with no GL texture
    float minPassAlpha = 2.0f;
    float maxPassAlpha = -1.0f;
    std::map<int, std::size_t> passSlots; // texture slot -> passes drawn off it
  };

  // Where a frame's render time goes, accumulated across a window of frames so
  // the numbers are steady enough to compare two builds.
  //
  // The phases are timed and everything finer is counted, deliberately. A
  // clock read per primitive would be a large fraction of what it is measuring
  // -- the map path draws 1630 primitives per frame in s01_e024, so timing each
  // one costs more than some of them do. The counters are what make the timings
  // interpretable: microseconds alone cannot tell you whether a phase is slow
  // because of the work or because of the number of times it asks GL to change
  // state.
  struct RenderStats
  {
    std::uint32_t frames = 0;

    // Microseconds, summed over `frames`.
    std::uint64_t entityListMicros = 0; // the entity depth sort
    std::uint64_t mapDrawMicros = 0;    // map primitives only
    std::uint64_t entityDrawMicros = 0; // model draw, base passes and specular
    std::uint64_t overlayMicros = 0;    // debug boxes, labels, axes
    std::uint64_t hudMicros = 0;
    // A glFinish at the end of the frame, so everything the driver deferred is
    // billed to one bucket instead of surfacing inside whichever later call
    // happens to fill its queue. Only collected while --frame-stats is on --
    // the finish itself is a stall and does not belong in a normal frame.
    std::uint64_t gpuDrainMicros = 0;
    // Everything before the first draw: viewport, the fog-colour clear, the
    // camera matrices, the fog state.
    std::uint64_t prologueMicros = 0;
    // The two glGetFloatv calls that snapshot the frame's matrices for the
    // click probe. A get is a sync point on many drivers.
    std::uint64_t matrixReadMicros = 0;

    // Counts, summed over `frames`.
    std::uint64_t mapPrimitives = 0;
    std::uint64_t mapTriangles = 0;
    std::uint64_t mapBatches = 0;      // glBegin/glEnd pairs
    std::uint64_t mapTextureBinds = 0; // glBindTexture calls
    std::uint64_t entityModels = 0;
    std::uint64_t entityPrimitives = 0;
    std::uint64_t entityTriangles = 0;
    std::uint64_t entityBatches = 0;
    std::uint64_t gleamTriangles = 0;
    // posedWorldNormal + modulator, the per-corner lighting evaluation.
    std::uint64_t lightingEvaluations = 0;
    // posedViewerVertex, the per-corner bone transform.
    std::uint64_t vertexTransforms = 0;
  };

  class MapViewer
  {
  public:
    ~MapViewer();

    void loadDecodedPsm2(const std::filesystem::path &path);
    void loadDiscSceneMap(const std::filesystem::path &discRoot, McbSceneSelection selection);
    bool cycleDiscScene(int direction);
    void setLeadPlayerView(std::optional<orphen::port::PlayerViewState> playerView);
    void setSceneObjectViews(orphen::port::SceneObjectViewList objects);
    // DAT_00355020, for the B overlay to draw. A copy: it is small and only
    // changes on a map load.
    void setClimbGraph(orphen::ported::entity::ClimbGraph graph) { climbGraph_ = std::move(graph); }
    // What the renderer will actually pose with, as opposed to a palette a
    // report rebuilds for itself.
    const orphen::port::SceneObjectViewList &sceneObjectViews() const { return sceneObjectViews_; }
    // The PSC3 draws of the last rendered frame. Empty on a headless run.
    const std::vector<EntityDrawProbe> &entityDrawProbes() const { return entityDrawProbes_; }
    // The entity texture slots, owned by the model store. Uploaded lazily on
    // the same schedule as the map's pages so headless runs never touch GL.
    void setTextureSlotCache(const orphen::ported::resource::TextureSlotCache *slots);
    void setFollowCameraPose(const orphen::ported::camera::CameraPose &pose);

    // The ported render pipeline's output for this frame. PortRuntime owns
    // both because the visibility pass mutates per-primitive fade state and so
    // has to run on the fixed simulation step, not on the render rate.
    void setRenderCamera(const orphen::ported::render::ViewProjection &viewProjection);
    // Opcode 0xDA's cGpffffb6f0: what GS register block 0x3D holds this frame
    // -- page 9 when zero, the displayed framebuffer otherwise (FUN_00200E38).
    void setShineSource(std::uint8_t cGpffffb6f0);
    void setMapDrawList(std::vector<orphen::ported::render::MapDrawItem> drawList);
    // DAT_00355628. Bounds the GL far plane and the fog band.
    void setDrawDistance(float drawDistance);
    float drawDistance() const { return drawDistance_; }

    // The scene environment block. Two colours, packed 0xRRGGBB, and they are
    // not the same one: DAT_00355678 is what the GS fogs toward (FUN_00200E38
    // :69 puts it in FOGCOL, register 0x3D) and DAT_00355674 is what the frame
    // is cleared to (:70, the clear sprite's RGBAQ). DAT_0035567c and
    // DAT_00355680 are the band the fog ramps across.
    // FUN_0022a418 seeds all three at scene load and the scene script may
    // overwrite them through opcodes 0xB9 and 0xBB -- so these are set per
    // scene by PortRuntime rather than derived from the draw distance here.
    void setFogColour(std::uint32_t packedRgb);
    void setClearColour(std::uint32_t packedRgb);
    void setFogBand(float nearDistance, float farDistance);
    // The VU1 per-vertex lighting block. Pushed per scene by PortRuntime for
    // the same reason the fog is: FUN_0022a418 seeds it and the scene script
    // may overwrite it through opcodes 0x96 and 0x97.
    void setSceneLighting(const orphen::ported::render::SceneLighting &lighting);
    const orphen::ported::render::SceneLighting &sceneLighting() const { return sceneLighting_; }
    // Rebuilds the specular half-vector, which moves with the camera and so has
    // to be refreshed every frame rather than only when the scene changes.
    // `forward` is DAT_0058bea0, the unit view direction.
    void setGleamDirection(const orphen::ported::psm2::Vec3 &forward);
    // Non-null makes render() measure the specular pass into the sink, clearing
    // it each frame, whether or not the pass is drawing.
    void setGleamProbeSink(std::vector<GleamProbe> *sink) { gleamProbeSink_ = sink; }
    // Non-null makes render() accumulate its phase timings and counters into
    // the sink. Null -- the default -- costs one predicted branch per counted
    // event and nothing else.
    void setRenderStatsSink(RenderStats *sink) { renderStatsSink_ = sink; }
    // --map-no-blend. Draws every map primitive opaque, the way the port did
    // before FUN_00211230's ABE block was ported. Diagnostic only.
    void setMapBlendDisabled(bool disabled) { mapBlendDisabled_ = disabled; }
    void setScreenSmearDisabled(bool disabled) { screenSmearDisabled_ = disabled; }
    // --no-depth-blur. Leaves out FUN_002020A8's passes.
    void setDepthBlurDisabled(bool disabled) { depthBlurDisabled_ = disabled; }
    // DAT_00355657, how many of FUN_002000C0's six FUN_002020A8 passes to draw;
    // 0 in game mode 0xC, which skips the block.
    void setDepthBlurLevel(int level) { depthBlurLevel_ = level; }
    // --map-base-slot. Draws only material slot 0, the way the port did before
    // FUN_00211230's slot loop was ported. Diagnostic only.
    void setMapBaseSlotOnly(bool baseOnly) { mapBaseSlotOnly_ = baseOnly; }
    // --entity-bound-texture. Ignores each PSC3 subdraw's own texture
    // selector, the way the port did before FUN_00212058's byte-6 block was
    // ported. Diagnostic only.
    void setEntityBoundTextureOnly(bool boundOnly) { entityBoundTextureOnly_ = boundOnly; }
    // Which of the derived-but-unconfirmed lighting behaviours are live.
    orphen::ported::render::SceneLighting &mutableSceneLighting() { return sceneLighting_; }
    std::uint32_t fogColour() const { return fogColourPacked_; }
    float fogNear() const { return fogNear_; }
    float fogFar() const { return fogFar_; }
    // Last framebuffer size seen by render(), so the next update() can widen
    // the cull frustum to whatever the window actually shows. Zero until the
    // first render, which is what headless --frames runs stay at.
    int lastFramebufferWidth() const { return lastFramebufferWidth_; }
    int lastFramebufferHeight() const { return lastFramebufferHeight_; }
    orphen::ported::psm2::Vec3 freeViewerMovement(float strafe, float forward) const;
    bool hasLeadPlayerView() const { return leadPlayerView_.has_value(); }
    float freeViewerYawDegrees() const { return cameraYawDegrees_; }
    void printLoadedSceneTree(std::ostream &output) const;
    // --dump-scene-resources <dir>: every decoded record of the loaded scene
    // bundle, written as cat<NN>_id<HHHH>.bin. The tree print already decodes
    // each one to sniff its magic; this keeps the bytes instead of the name,
    // which is the only way to read a format the runtime does not parse yet.
    std::size_t dumpSceneResources(const std::filesystem::path &directory) const;
    void resetCamera();
    void update(float deltaSeconds, const orphen::port::InputSnapshot &input);
    // F1's fly camera. Driven once per rendered frame on wall-clock time by
    // main(), never from update(), so the simulation cannot see it.
    void updateFlyCamera(float deltaSeconds, const orphen::port::InputSnapshot &input);
    bool flyCameraActive() const { return flyCameraActive_; }
    void placeFlyCamera(const orphen::ported::psm2::Vec3 &eye, float yawRadians, float pitchRadians)
    {
      flyCamera_.placeAt(eye, yawRadians, pitchRadians);
    }
    // The fly view's entity tree (harness/entity_tree.h). The runtime owns the
    // pool, so it hands the tree over before updateFlyCamera and the selected
    // entity's inspector lines after it.
    void setEntityTree(EntityTree tree) { entityTree_ = std::move(tree); }
    // Whether a click at this window pixel belongs to the tree rather than to
    // the probe. Measured against the last frame drawn, which is what the
    // pointer was aimed at.
    bool entityTreeCovers(int pixelX, int pixelY) const;
    // The same for all of the fly view's own UI: the menu bar, an open menu
    // (which takes every click), the panels and the tree.
    bool harnessUiCovers(int pixelX, int pixelY) const;
    // The menu bar (harness/harness_menu.h). The runtime hands over the lead's
    // numbers before updateFlyCamera and takes what the menus asked for after.
    void setPlayerParams(const PlayerParamsView &view) { playerParams_ = view; }
    void setInventory(InventoryView view) { inventory_ = std::move(view); }
    // Either panel that inventoryView() feeds is open.
    bool inventoryVisible() const { return flyCameraActive_ && (inventoryVisible_ || itemsVisible_); }
    std::vector<HarnessRequest> takeHarnessRequests();
    // The Voice Check panel. The viewer owns the id being stepped or typed; the
    // runtime describes it before updateFlyCamera.
    bool voiceCheckVisible() const { return flyCameraActive_ && voiceCheckVisible_; }
    int voiceCheckVoiceId() const { return voiceCheckVoiceId_; }
    void setVoiceCheck(VoiceCheckView view) { voiceCheck_ = std::move(view); }
    // The id box has the keyboard; main() tells the window.
    bool textEntryActive() const { return voiceCheckVisible() && voiceCheckTyped_.has_value(); }
    // The Map Select panel. The viewer owns the section being stepped; the
    // runtime lists it before updateFlyCamera.
    bool mapSelectVisible() const { return flyCameraActive_ && mapSelectVisible_; }
    int mapSelectSection() const { return mapSelectSection_; }
    void setMapSelect(MapSelectView view) { mapSelect_ = std::move(view); }
    // The Settings panel's volume as a gain, for main() to hand the audio
    // device each frame.
    float outputVolume() const { return static_cast<float>(settings_.volumePercent) / 100.0f; }
    void setOutputVolumePercent(int percent) { settings_.volumePercent = percent; }
    int outputVolumePercent() const { return settings_.volumePercent; }
    // Texture slot 0x30, the game's debug font, when it is resident.
    DebugFont debugFont() const;
    // The SCENE menu's Story Map item, once per pick. main() owns the map.
    bool takeStoryMapRequest() { return std::exchange(storyMapRequested_, false); }
    // The slot the inspector window should show, while there is one to show:
    // flying, and something selected.
    std::optional<std::size_t> inspectedEntitySlot() const;
    // What a click on the slot's row does. False when it is not in the tree
    // or the fly camera is not up. A click in the world selects without
    // `frame`, so the camera stays where it was aimed from.
    bool selectEntity(std::size_t slot, bool frame = true);
    // The map primitive the inspector should show instead, while flying. A
    // selection holds either an entity or a primitive, never both.
    std::optional<std::size_t> inspectedMapPrimitive() const;
    // Whether the primitive was in the fly view's draw list on the last frame,
    // and with what fade byte. For the inspector.
    std::optional<orphen::ported::render::MapDrawItem> flyViewDrawItem(std::size_t primitiveIndex) const;
    void setEntityInspectorLines(InspectorLines lines) { entityInspectorLines_ = std::move(lines); }
    // The inspector window's picture, into whatever window is current.
    void renderEntityInspector(int framebufferWidth, int framebufferHeight) const;
    void render(int framebufferWidth, int framebufferHeight) const;

    // The object gallery (runtime/object_gallery.h). The runtime builds the
    // shelf and opens it here; while it is open render() draws the shelf
    // instead of the scene, on an empty floor through an orbit camera the
    // viewer owns. It rides the fly view's menus, so opening it turns the fly
    // camera on, and turning that off closes it.
    void setGalleryActive(bool active);
    bool galleryActive() const { return galleryActive_; }
    // Every step while open: the shelf's description, its posed models, and the
    // texture cache those models were bound into.
    void setGalleryFrame(GalleryView view,
                         orphen::port::SceneObjectViewList objects,
                         const orphen::ported::resource::TextureSlotCache *textures);
    // FUN_0025d0e0's output: the full-screen fade quad's colour and coverage.
    // Drawn over the scene and under both debug overlays, which is where the
    // original's own overlay sits relative to the debug text.
    void setScreenFadeOverlay(std::uint32_t packedRgb, std::uint8_t alpha);
    std::uint32_t screenFadeRgb() const { return screenFadeRgb_; }
    std::uint8_t screenFadeAlpha() const { return screenFadeAlpha_; }

    // FUN_00255CE8's quad, the game over's own black overlay. It goes into GS
    // sort bucket **2** rather than the fade's 0x1007, which puts it under the
    // map and under every entity -- a hardware capture with its alpha at 0xFF
    // still shows the room, once DAT_00355700 is forced back above 3. So all it
    // can actually cover is the backdrop, and it is drawn here in the same
    // place: over the fog-colour clear, before the world.
    void setWorldUnderlayAlpha(std::uint8_t alpha) { worldUnderlayAlpha_ = alpha; }

    // FUN_002D7038's quad in the same bucket: the dark tint behind a summon.
    // The alpha is on the GS scale, 0x80 = 1.0.
    void setSummonVeil(std::uint32_t rgb, std::uint8_t alpha)
    {
      summonVeilRgb_ = rgb;
      summonVeilAlpha_ = alpha;
    }

    // FUN_002025E0's output for this frame (see ported/render/original_lens_flare.h):
    // the sun disc in bucket 2, drawn after the backdrop and before both the
    // underlay and the map; the rings in bucket 0x1009, under the dialogue
    // text; and the white wash, FUN_0025D0E0 in bucket 0x1007, under the bars
    // and the fade. Default-constructed hides all three.
    void setLensFlare(orphen::ported::render::LensFlareFrame frame) { lensFlare_ = std::move(frame); }
    // The 8x4 block of the 640x224 field FUN_002025E0 reads back next. render()
    // samples it from the finished picture; lensFlareSample() is r+g+b summed
    // the way the original sums its 32 pixels, or nothing before the first
    // sample. It is kept, not consumed, so a catch-up step with no render in
    // between reads the picture that is still on screen.
    void setLensFlareSampleRect(std::optional<orphen::ported::render::LensFlareSampleRect> rect)
    {
      lensFlareSampleRect_ = rect;
    }
    std::optional<int> lensFlareSample() const { return lensFlareSample_; }

    // The dialogue system's sprite list for this frame -- FUN_00237fc0's
    // 300-entry glyph array, reduced to what is actually placed. Drawn over the
    // fade, out of the texture slots, in the order given. Empty hides it.
    void setDialogueSprites(std::vector<orphen::ported::text::DialogueSprite> sprites);

    // What the last drawDialogueSprites pass actually put on the screen. A
    // glyph that reaches the sprite list but not the framebuffer is invisible
    // for a reason this tally names, which is the difference between a
    // dialogue-system bug and a renderer one.
    struct DialogueDrawTally
    {
      int submitted = 0;
      int noSlotTexture = 0;  // the slot has no decoded page
      int emptyTexture = 0;   // the page decoded to nothing
      int noBankTexture = 0;  // the 4-bit CLUT window could not be built
      int degenerate = 0;     // the quad collapsed to zero pixels
    };
    const DialogueDrawTally &dialogueDrawTally() const { return dialogueDrawTally_; }

    // FUN_00207de8's screen-space UI quads for this frame -- the battle target
    // pentagon so far. Four free corners each, so they cannot go through the
    // dialogue path, and a CLUT bank that picks one of a 4-bit sheet's sixteen
    // palettes. Drawn with the captions, over the fade. Empty hides them.
    void setHudQuads(std::vector<orphen::ported::render::HudQuad> quads);
    // FUN_00202ff8's full-screen layers: the same packet path, but bucket
    // 0x1007 and submitted after the bars and the fade, so they draw over the
    // pips and under the bars, the fade and the text.
    void setScreenLayerQuads(std::vector<orphen::ported::render::HudQuad> quads)
    {
      screenLayerQuads_ = std::move(quads);
    }

    // FUN_0020f3e0's output: the billboard quads of every entity the skeletal
    // pass refused. Already in the original's view space and already in draw
    // order, so this pass only has to bind and submit.
    void setSpriteQuads(std::vector<orphen::ported::render::SpriteQuad> quads)
    {
      spriteQuads_ = std::move(quads);
    }
    std::size_t spriteQuadCount() const { return spriteQuads_.size(); }

    // FUN_0020C290's four background models, already turned into world-space
    // primitives. Drawn *before* the map, with the depth test and the depth
    // mask both off -- see ported/render/original_background_model.h for why
    // that is what the GS does with them.
    void setBackgroundQuads(std::vector<orphen::ported::render::BackgroundQuad> quads)
    {
      backgroundQuads_ = std::move(quads);
    }
    std::size_t backgroundQuadCount() const { return backgroundQuads_.size(); }

    // FUN_0025cfb8's cinematic bars: the height of each one, in units of the
    // original's 640x448 virtual screen, 0..60. Drawn under the fade, which is
    // the bucket order the two share, and under both text overlays. Zero hides
    // them.
    void setLetterboxBarHeight(int height) { letterboxBarHeight_ = height; }

    // FUN_00201a38's screen smear: the previous frame blended back over this
    // one. The quad is built on the simulation step (it owns a ramp) and only
    // drawn here. nullopt draws nothing, which is also what stops the capture
    // from costing anything on the vast majority of frames.
    //
    // Bucket 0x1006, so it goes over the world and *under* the bars, the fade
    // and both text overlays.
    void setFrameFeedbackQuad(std::optional<orphen::ported::render::FeedbackQuad> quad)
    {
      frameFeedbackQuad_ = std::move(quad);
    }

    // FUN_00268270's placed glyphs for this frame, drained from the ported
    // debug text buffer by PortRuntime on the simulation step.
    void setOriginalDebugGlyphs(std::vector<orphen::ported::debug::DebugGlyph> glyphs);

    // PC-only, --wait-markers: which of the cutscene's waits are holding it this
    // frame, drawn as a panel in the top-left corner.
    struct WaitMarkers
    {
      bool enabled = false;
      bool voice = false;                 // text code 0x1A on a clip still playing
      std::int32_t holdTicks = 0;         // text code 0x0C's pause, in 0x20-a-frame ticks
      std::array<std::uint32_t, 4> timerFramesLeft{}; // FUN_0025ce30, per channel
    };
    void setWaitMarkers(const WaitMarkers &markers) { waitMarkers_ = markers; }
    // Left click: report every entity triangle under this pixel, drawn or not.
    void probeAt(int pixelX, int pixelY) const;

    orphen::ported::psm2::Psm2RuntimeState *loadedMap();
    const orphen::ported::psm2::Psm2RuntimeState *loadedMap() const;
    const SceneResourceProvider *loadedSceneResources() const;
    const std::string &loadedSourceDescription() const { return loadedSourceDescription_; }
    // The scene currently loaded from the disc, or nullopt when the map came
    // from --psm2. `section` is the stage number, which FUN_0022a418:50 uses as
    // the map-streamed prop bank.
    std::optional<McbSceneSelection> loadedDiscScene() const
    {
      if (discScenes_.empty() || currentDiscSceneIndex_ >= discScenes_.size())
      {
        return std::nullopt;
      }
      return discScenes_[currentDiscSceneIndex_];
    }
    // Every scene MCB0.BIN has a slot for, empty until a disc scene loads.
    const std::vector<McbSceneSelection> &discScenes() const { return discScenes_; }
    std::size_t loadedTexturePageCount() const { return texturePages_.size(); }
    const std::vector<LoadedDiscTexturePage> &loadedTexturePages() const { return texturePages_; }

    // FUN_0022A178's result: which loaded page sits in each of the ten global
    // map slots, -1 for a slot the scene's table leaves at zero. A map
    // primitive's material type byte and a background model's texture byte
    // are both **global slot numbers**, not page indices; the two only agree
    // when the table starts at slot 0. s05_e018's starts at slot 1.
    static constexpr std::size_t kMapTextureSlotCount = 10;
    void setMapTextureSlotPages(const std::array<int, kMapTextureSlotCount> &pageForSlot);
    std::uint64_t loadedMapGeneration() const { return loadedMapGeneration_; }
    // --dump-map-textures. One binary PAM (P7, RGB_ALPHA) per decoded page,
    // named page<N>_tex_<id>.pam. Needs no GL context, so it works under
    // --load-only. The alpha channel is the point: a page read as RGB alone
    // says nothing about which parts of it a blended pass will actually show.
    std::size_t dumpTexturePages(const std::filesystem::path &directory) const;

    // The billboard pass, FUN_0020f3e0/FUN_0020f510. Drawn after the world so
    // it tests against the depth already there.
    //
    // `modelView` is for a camera other than the one the quads were built for
    // -- the fly camera -- and takes the game camera's view space to its own.
    // Null is identity. Only quads whose bucket is in [firstBucket, lastBucket]
    // are drawn: a depth-blur pass has to cover the sprites behind it.
    void drawSpriteQuads(const float *modelView,
                         int firstBucket,
                         int lastBucket) const;

  private:
    std::optional<orphen::ported::psm2::Psm2RuntimeState> map_;
    std::string loadedSourceDescription_ = "none";
    std::uint64_t loadedMapGeneration_ = 0;
    std::filesystem::path discRoot_;
    std::vector<McbSceneSelection> discScenes_;
    std::size_t currentDiscSceneIndex_ = 0;
    std::optional<SceneResourceProvider> sceneResources_;
    std::vector<LoadedDiscTexturePage> texturePages_;
    std::optional<orphen::port::PlayerViewState> leadPlayerView_;
    orphen::port::SceneObjectViewList sceneObjectViews_;
    mutable std::vector<unsigned int> uploadedTextureIds_;
    mutable bool textureUploadDirty_ = false;
    // Identity until FUN_0022A178 says otherwise; see setMapTextureSlotPages.
    std::array<int, kMapTextureSlotCount> mapSlotPages_{0, 1, 2, 3, 4, 5, 6, 7, 8, 9};
    mutable std::vector<unsigned int> mapSlotTextureIds_;
    // The GL names for slots 0..9, built from the two caches above.
    const std::vector<unsigned int> &mapSlotTextureIds() const;
    const orphen::ported::resource::TextureSlotCache *textureSlots_ = nullptr;
    mutable std::vector<unsigned int> slotTextureIds_;
    mutable bool slotTextureUploadDirty_ = true;
    // Which generation of the slot cache slotTextureIds_ was built from. The
    // cache is refilled in place on a scene reload, so its address cannot tell
    // us the pixels changed.
    mutable std::uint64_t uploadedSlotGeneration_ = 0;
    orphen::ported::psm2::Vec3 cameraTarget_{};
    float cameraDistance_ = 12.0f;
    float cameraYawDegrees_ = 35.0f;
    float cameraPitchDegrees_ = -55.0f;
    orphen::ported::camera::CameraPose followCameraPose_;
    FlyCamera flyCamera_;
    bool flyCameraActive_ = false;
    // F3: draw every map primitive from the fly camera instead of the list the
    // game camera's visibility pass kept.
    bool flyCameraWholeMap_ = false;
    // F4: the game camera's own finished frame in the fly view's corner.
    bool flyCameraInset_ = true;
    mutable std::vector<orphen::ported::render::MapDrawItem> wholeMapDrawList_;
    mutable std::uint64_t wholeMapDrawListGeneration_ = 0;
    // F5 hides the tree; a click on a row selects the entity and frames it.
    EntityTree entityTree_;
    bool entityTreeVisible_ = true;
    int entityTreeScroll_ = 0;
    int entityTreeHoveredRow_ = -1;
    std::optional<std::size_t> selectedEntitySlot_;
    // A click in the fly view that lands on the map selects the primitive; the
    // one under the pointer is tinted every frame (harness/map_pick.h). The
    // generation drops a selection when the map it indexed is replaced.
    std::optional<std::size_t> selectedMapPrimitive_;
    std::uint64_t selectedMapPrimitiveGeneration_ = 0;
    std::optional<std::size_t> hoveredMapPrimitive_;
    InspectorLines entityInspectorLines_;
    int entityInspectorScroll_ = 0;
    // The menu bar's state. Commands from the menus, the F-keys and the panels
    // all go through runMenuCommand, so a key and its menu item cannot drift.
    int openMenu_ = -1;
    bool playerParamsVisible_ = false;
    PlayerParamsView playerParams_;
    bool inventoryVisible_ = false;
    bool itemsVisible_ = false;
    InventoryView inventory_;
    bool settingsVisible_ = false;
    SettingsView settings_;
    bool voiceCheckVisible_ = false;
    VoiceCheckView voiceCheck_;
    // FUN_002696a0 starts DAT_003550CC at 1.
    int voiceCheckVoiceId_ = 1;
    std::optional<std::string> voiceCheckTyped_;
    bool mapSelectVisible_ = false;
    bool storyMapRequested_ = false;
    MapSelectView mapSelect_;
    // uGpffffbdd4, FUN_00268E20's section. Kept across closing the panel, as
    // the original keeps it across closing the menu; -1 until first opened,
    // which starts it on the scene on screen.
    int mapSelectSection_ = -1;
    // FUN_002696a0's step: past either end jumps to the other.
    void stepVoiceCheckId(int delta);
    void playVoiceCheck(int clip);
    // The typed number becomes the id, clamped to the table. False when nothing
    // was typed.
    bool commitVoiceCheckTyped();
    void updateTextEntry(const orphen::port::InputSnapshot &input);
    // The open panels, built for this framebuffer from the current numbers,
    // in draw order.
    struct OpenToolPanel
    {
      ToolPanelKind kind;
      ToolPanel panel;
    };
    std::vector<OpenToolPanel> toolPanels(int framebufferWidth, int framebufferHeight) const;
    bool &toolPanelVisible(ToolPanelKind kind);
    bool toolPanelVisible(ToolPanelKind kind) const;
    void drawMenusAndPanels(int framebufferWidth, int framebufferHeight) const;

    // The object gallery's half. See setGalleryActive.
    struct GalleryOrbit
    {
      orphen::ported::psm2::Vec3 target{};
      float distance = 4.0f;
    };
    bool galleryActive_ = false;
    GalleryView galleryView_;
    orphen::port::SceneObjectViewList galleryObjects_;
    const orphen::ported::resource::TextureSlotCache *galleryTextures_ = nullptr;
    FlyCamera galleryCamera_;
    GalleryOrbit galleryOrbit_;
    GalleryOrbit galleryOrbitGoal_;
    float galleryYaw_ = 1.5707964f;
    float galleryPitch_ = -0.2f;
    bool galleryShowingAll_ = false;
    // The shelf index the goal was last aimed at; -1 snaps on the next frame.
    int galleryFramedIndex_ = -1;
    bool gallerySnapPending_ = true;
    // A/D and W/S are read as presses, from the fly camera's held axes.
    float galleryPreviousMoveRight_ = 0.0f;
    float galleryPreviousMoveForward_ = 0.0f;
    mutable std::vector<unsigned int> gallerySlotTextureIds_;
    mutable std::map<unsigned int, unsigned int> galleryClutBankTextureIds_;
    mutable std::uint64_t galleryUploadedGeneration_ = 0;
    mutable bool galleryTexturesDirty_ = true;
    void updateGallery(float deltaSeconds, const orphen::port::InputSnapshot &input);
    void aimGalleryCamera(bool snap);
    void placeGalleryCamera();
    void renderGalleryPass(int framebufferWidth, int framebufferHeight) const;
    void ensureGalleryTexturesUploaded() const;
    void releaseGalleryTextures() const;
    unsigned int galleryClutBankTexture(int slot, int bank) const;
    // How much of the window's left the gallery panel takes, in pixels; the
    // shelf is drawn in the rest.
    int galleryPanelWidthPixels() const;
    std::vector<HarnessRequest> harnessRequests_;
    // The pointer as of the last update, for hover highlights in render().
    bool pointerInWindow_ = false;
    int pointerX_ = 0;
    int pointerY_ = 0;
    MenuBar menuBar() const;
    void runMenuCommand(MenuCommand command);
    // Takes the click and the hover when they land on the menus, so the tree
    // and the world pick under them do not see them as well.
    void updateMenuBar(orphen::port::InputSnapshot &input);
    void updateEntityTree(const orphen::port::InputSnapshot &input);
    void updateWorldPick(const orphen::port::InputSnapshot &input);
    // The map list the fly view draws: the game's culled one, or F3's whole map.
    const std::vector<orphen::ported::render::MapDrawItem> &flyViewMapDrawList() const;
    EntityTreeLayout entityTreeLayout(int framebufferWidth, int framebufferHeight) const;
    void snapFlyCameraToGame();
    // One full frame. render() runs it once, or twice while flying with the
    // inset up -- the game's frame, then the fly camera's.
    void renderPass(int framebufferWidth, int framebufferHeight, bool flying) const;
    void drawFlyCameraInset(int framebufferWidth, int framebufferHeight) const;
    const std::vector<orphen::ported::render::MapDrawItem> &wholeMapDrawList() const;
    std::optional<orphen::ported::render::ViewProjection> renderCamera_;
    std::uint8_t cGpffffb6f0_shineSource_ = 0;
    std::vector<orphen::ported::render::MapDrawItem> mapDrawList_;
    // Captured each frame so a click can build its ray in exactly the space the
    // frame was drawn in, rather than re-deriving the camera and hoping.
    mutable std::array<float, 16> probeModelView_{};
    mutable std::array<float, 16> probeProjection_{};
    mutable bool probeMatricesValid_ = false;
    mutable int lastFramebufferWidth_ = 0;
    mutable int lastFramebufferHeight_ = 0;
    // DAT_00355628, seeded from DAT_0032538c's 32.0 default (FUN_0022a360).
    float drawDistance_ = 32.0f;
    // FUN_0022a418's own defaults, for the case where no scene has been loaded
    // and nothing has pushed the block through. 0x505050 over 8..32.
    std::uint32_t clearColourPacked_ = 0x505050;
    std::uint32_t fogColourPacked_ = 0x505050;
    float fogColour_[3] = {0x50 / 255.0f, 0x50 / 255.0f, 0x50 / 255.0f};
    float fogNear_ = 8.0f;
    float fogFar_ = 32.0f;
    orphen::ported::render::SceneLighting sceneLighting_;
    std::vector<GleamProbe> *gleamProbeSink_ = nullptr;
    mutable std::vector<EntityDrawProbe> entityDrawProbes_;
    RenderStats *renderStatsSink_ = nullptr;
    DebugTextRenderer debugText_;
    std::vector<orphen::ported::debug::DebugGlyph> originalDebugGlyphs_;
    std::uint32_t screenFadeRgb_ = 0;
    std::uint8_t screenFadeAlpha_ = 0;
    std::uint8_t worldUnderlayAlpha_ = 0;
    std::uint32_t summonVeilRgb_ = 0;
    std::uint8_t summonVeilAlpha_ = 0;
    orphen::ported::render::LensFlareFrame lensFlare_;
    std::optional<orphen::ported::render::LensFlareSampleRect> lensFlareSampleRect_;
    mutable std::optional<int> lensFlareSample_;
    std::vector<orphen::ported::text::DialogueSprite> dialogueSprites_;
    std::vector<orphen::ported::render::HudQuad> hudQuads_;
    std::vector<orphen::ported::render::HudQuad> screenLayerQuads_;
    // One GL texture per (slot, CLUT bank) the frame actually asks for, keyed
    // `slot << 8 | bank`. Built on demand and thrown away with the slot
    // textures, because it is the same sheet read a different way.
    mutable std::map<unsigned int, unsigned int> clutBankTextureIds_;
    std::vector<orphen::ported::render::SpriteQuad> spriteQuads_;
    std::vector<orphen::ported::render::BackgroundQuad> backgroundQuads_;
    // FUN_0025cfb8's `iGpffffbd8c >> 5`, 0..60.
    int letterboxBarHeight_ = 0;
    std::optional<orphen::ported::render::FeedbackQuad> frameFeedbackQuad_;
    // The previous frame, captured out of the back buffer at the end of the
    // game's own composite. The original samples the *other* framebuffer, which
    // on a double-buffered console is the finished frame the player is looking
    // at; this is the same picture.
    //
    // Power-of-two and larger than the window, with the used fraction tracked
    // separately, because a fixed-function context is not promised
    // GL_ARB_texture_non_power_of_two.
    // The picture so far, copied out for each depth-blur pass.
    mutable unsigned int depthBlurTexture_ = 0;
    mutable int depthBlurTextureWidth_ = 0;
    mutable int depthBlurTextureHeight_ = 0;
    // Empty until the first pass builds it; 0 if that failed.
    mutable std::optional<unsigned int> depthBlurProgram_;
    mutable unsigned int frameFeedbackTexture_ = 0;
    mutable int frameFeedbackTextureWidth_ = 0;
    mutable int frameFeedbackTextureHeight_ = 0;
    mutable int frameFeedbackCapturedWidth_ = 0;
    mutable int frameFeedbackCapturedHeight_ = 0;
    // H: FUN_00268270's overlay, the game's own debug readout. Off by default,
    // because it covers the game's picture: the port holds DAT_003555DA and
    // DAT_003555DC on -- there is no way into either byte yet -- so the
    // detailed readout is always selected, where retail only shows it in a
    // debug build.
    bool originalDebugTextVisible_ = false;
    WaitMarkers waitMarkers_;
    // B: the in-world debug drawing -- magenta collision boxes, entity labels,
    // the lead player's box and ground triangle, and the origin axes. Separate
    // from the overlay above, which is screen-space text. Off by default,
    // because it covers the game's picture.
    bool debugOverlayVisible_ = false;
    orphen::ported::entity::ClimbGraph climbGraph_;
    bool wireframe_ = false;
    bool mapBlendDisabled_ = false;
    bool screenSmearDisabled_ = false;
    bool depthBlurDisabled_ = false;
    int depthBlurLevel_ = 0;
    bool mapBaseSlotOnly_ = false;
    bool entityBoundTextureOnly_ = false;

    void loadDiscSceneAtIndex(std::size_t sceneIndex);
    void setTexturePages(std::vector<LoadedDiscTexturePage> texturePages);
    void releaseUploadedTextures() const;
    void releaseSlotTextures() const;
    void ensureTexturesUploaded() const;
    void ensureSlotTexturesUploaded() const;
    // The 4:3 box the game's picture occupies inside the window.
    struct ViewportRect
    {
      int x = 0;
      int y = 0;
      int width = 0;
      int height = 0;
    };
    static ViewportRect gameViewportRect(int framebufferWidth, int framebufferHeight);
    static void copyGameView(const ViewportRect &gameView,
                             unsigned int &texture,
                             int &textureWidth,
                             int &textureHeight);
    void captureFrameFeedbackSource(const ViewportRect &gameView) const;
    // HudQuads clipped to the game's picture, from anywhere in the frame: sets
    // the full-window viewport drawHudQuads expects and puts back the viewport,
    // scissor, cull, blend and texture state the world pass had.
    void drawGameViewHudQuads(const std::vector<orphen::ported::render::HudQuad> &quads,
                              int framebufferWidth,
                              int framebufferHeight) const;
    // FUN_002F9918's read of the lens flare's block, into lensFlareSample_.
    void sampleLensFlare(const ViewportRect &gameView) const;
    // An untextured, alpha-blended quad over the game's picture: FUN_0025D0E0.
    void drawScreenOverlayQuad(const ViewportRect &gameView,
                               std::uint32_t packedRgb,
                               std::uint8_t alpha) const;
    void drawFrameFeedbackQuad(const ViewportRect &gameView) const;
    // FUN_002020A8, from inside the world pass with its matrices current.
    void drawDepthBlurPass(const orphen::ported::render::DepthBlurPass &pass,
                           const ViewportRect &gameView) const;

    // Where the original's 640x448 virtual screen lands in the window.
    //
    // FUN_00207938 addresses that screen for every 2D thing the engine draws --
    // the cinematic bars, the subtitles, the debug text -- and on the GS it *is*
    // the displayed frame, so all 640x448 of it covers all of the picture. The
    // port's picture is the 4:3 box, so the fit is that box, and the scale is
    // not uniform: the field was 640x224 and the display stretched it back to
    // 4:3, which is exactly where the half-height y unit comes from.
    //
    // All three overlays go through this, because the whole point of the bars is
    // that the text clears them -- fit two of them differently and the 0x1E the
    // subtitles move by stops meaning anything.
    struct ScreenFit
    {
      float offsetX = 0.0f;
      float offsetY = 0.0f;
      float scaleX = 1.0f;
      float scaleY = 1.0f;
    };
    ScreenFit originalScreenFit(int framebufferWidth, int framebufferHeight) const;

    // FUN_0025cfb8's two flat black sprites.
    void drawLetterboxBars(int framebufferWidth, int framebufferHeight) const;
    // FUN_00239020's sprites, in the same screen the bars use.
    // The entries whose sort bucket is in [firstBucket, lastBucket].
    void drawDialogueSprites(int framebufferWidth,
                             int framebufferHeight,
                             int firstBucket,
                             int lastBucket) const;
    // FUN_00207de8's UI quads, in that same screen.
    void drawHudQuads(const std::vector<orphen::ported::render::HudQuad> &quads,
                      int framebufferWidth,
                      int framebufferHeight) const;
    // FUN_00255CE8. Assumes the game viewport is already current.
    void drawWorldUnderlay(std::uint32_t rgb, float alpha) const;
    // The 4-bit read of a slot's sheet through one CLUT bank; 0 when the slot
    // is empty. See BmpaTexture::clutBankPixels.
    unsigned int clutBankTexture(int slot, int bank) const;
    mutable DialogueDrawTally dialogueDrawTally_;
    void applyFogState(bool enabled) const;
  };

} // namespace orphen::harness
