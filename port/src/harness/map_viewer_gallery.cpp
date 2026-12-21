// The object gallery's half of the MapViewer: its orbit camera and its keys.
// The draw pass is in map_viewer.cpp, beside the model path it shares; the
// shelf itself is runtime/object_gallery.*. PC-only throughout.

#include "harness/map_viewer.h"

#include <algorithm>
#include <cmath>

namespace orphen::harness
{

  namespace
  {
    // FlyCamera's vertical field of view, which the gallery camera shares.
    constexpr float kHalfVerticalFov = 30.0f * 3.14159265f / 180.0f;
    // Room around a framed item, as FlyCamera::frame leaves it.
    constexpr float kFrameMargin = 1.5f;
    constexpr float kMinimumDistance = 0.6f;
    constexpr float kMaximumDistance = 800.0f;
    constexpr float kRadiansPerPixel = 0.006f;
    constexpr float kPitchLowest = -1.45f;
    constexpr float kPitchHighest = 1.2f;
    // Each wheel notch moves the camera this much closer.
    constexpr float kZoomStep = 0.85f;
    // How quickly the camera glides to a new item: the remaining distance
    // shrinks by e every 1/kGlideRate seconds.
    constexpr float kGlideRate = 7.0f;
    constexpr float kOverviewMargin = 1.1f;
    constexpr float kOverviewPitch = -0.5f;
    // A held fly-camera axis past this counts as the key being down.
    constexpr float kKeyThreshold = 0.5f;

    float framingDistance(float radius)
    {
      return std::clamp(kFrameMargin * radius / std::sin(kHalfVerticalFov), kMinimumDistance, kMaximumDistance);
    }
  } // namespace

  void MapViewer::setGalleryActive(bool active)
  {
    if (active == galleryActive_)
    {
      return;
    }
    galleryActive_ = active;
    openMenu_ = -1;
    if (active)
    {
      // The gallery rides the fly view's menus. Coming from the game camera,
      // start the fly camera where the game's is, so leaving the gallery lands
      // somewhere sensible.
      if (!flyCameraActive_)
      {
        flyCameraActive_ = true;
        snapFlyCameraToGame();
      }
      selectedEntitySlot_.reset();
      selectedMapPrimitive_.reset();
      galleryShowingAll_ = false;
      galleryFramedIndex_ = -1;
      gallerySnapPending_ = true;
      galleryTexturesDirty_ = true;
      return;
    }
    galleryView_ = {};
    galleryObjects_.clear();
    galleryTextures_ = nullptr;
    releaseGalleryTextures();
  }

  void MapViewer::setGalleryFrame(GalleryView view,
                                  orphen::port::SceneObjectViewList objects,
                                  const orphen::ported::resource::TextureSlotCache *textures)
  {
    galleryView_ = std::move(view);
    galleryObjects_ = std::move(objects);
    if (textures != galleryTextures_)
    {
      galleryTextures_ = textures;
      galleryTexturesDirty_ = true;
    }
    if (gallerySnapPending_)
    {
      gallerySnapPending_ = false;
      aimGalleryCamera(true);
      placeGalleryCamera();
    }
  }

  // Points the goal at the selected item, or the whole shelf; `snap` puts the
  // camera there at once instead of gliding.
  void MapViewer::aimGalleryCamera(bool snap)
  {
    if (galleryView_.items.empty())
    {
      galleryOrbitGoal_.target = {0.0f, 0.0f, 0.8f};
      galleryOrbitGoal_.distance = 4.0f;
    }
    else if (galleryShowingAll_)
    {
      // Fit the shelf's width to the view's width -- the view is the window
      // right of the panel, often taller than wide -- and its height to the
      // view's height, then stand back by half its depth so the front row is
      // in the picture too.
      const float viewWidth = static_cast<float>(std::max(1, lastFramebufferWidth_ - galleryPanelWidthPixels()));
      const float viewHeight = static_cast<float>(std::max(1, lastFramebufferHeight_));
      const float tanHalfVertical = std::tan(kHalfVerticalFov);
      const float tanHalfHorizontal = tanHalfVertical * viewWidth / viewHeight;
      const float distance = std::max(galleryView_.lineupHalfWidth / tanHalfHorizontal,
                                      0.5f * galleryView_.lineupHeight / tanHalfVertical) *
                                 kOverviewMargin +
                             galleryView_.lineupHalfDepth;
      galleryOrbitGoal_.target = galleryView_.lineupCentre;
      galleryOrbitGoal_.distance = std::clamp(distance, kMinimumDistance, kMaximumDistance);
      // A grid reads better from above; leave a steeper choice alone.
      galleryPitch_ = std::min(galleryPitch_, kOverviewPitch);
    }
    else
    {
      const int selected = std::clamp(galleryView_.selected, 0, static_cast<int>(galleryView_.items.size()) - 1);
      const auto &item = galleryView_.items[static_cast<std::size_t>(selected)];
      galleryOrbitGoal_.target = item.centre;
      galleryOrbitGoal_.distance = framingDistance(item.radius);
    }
    galleryFramedIndex_ = galleryView_.selected;
    if (snap)
    {
      galleryOrbit_ = galleryOrbitGoal_;
    }
  }

  // The orbit as a FlyCamera pose: back off from the target along the view.
  // FlyCamera's forward for a heading and pitch is (cos p cos y, cos p sin y,
  // sin p) in game space.
  void MapViewer::placeGalleryCamera()
  {
    const float cy = std::cos(galleryYaw_);
    const float sy = std::sin(galleryYaw_);
    const float cp = std::cos(galleryPitch_);
    const float sp = std::sin(galleryPitch_);
    const orphen::ported::psm2::Vec3 eye{galleryOrbit_.target.x - cp * cy * galleryOrbit_.distance,
                                         galleryOrbit_.target.y - cp * sy * galleryOrbit_.distance,
                                         galleryOrbit_.target.z - sp * galleryOrbit_.distance};
    galleryCamera_.placeAt(eye, galleryYaw_, galleryPitch_);
  }

  void MapViewer::updateGallery(float deltaSeconds, const orphen::port::InputSnapshot &input)
  {
    orphen::port::InputSnapshot underMenus = input;
    updateTextEntry(input);
    updateMenuBar(underMenus);

    const auto request = [this](HarnessRequest::Kind kind, int delta) {
      HarnessRequest out;
      out.kind = kind;
      out.delta = delta;
      harnessRequests_.push_back(out);
    };
    // A/D and W/S, as presses. The window only fills these axes while the fly
    // camera is up, which it always is under the gallery.
    if (!textEntryActive())
    {
      const float right = input.flyMoveRight;
      if (right > kKeyThreshold && galleryPreviousMoveRight_ <= kKeyThreshold)
      {
        request(HarnessRequest::Kind::GallerySelect, 1);
      }
      else if (right < -kKeyThreshold && galleryPreviousMoveRight_ >= -kKeyThreshold)
      {
        request(HarnessRequest::Kind::GallerySelect, -1);
      }
      const float forward = input.flyMoveForward;
      if (forward > kKeyThreshold && galleryPreviousMoveForward_ <= kKeyThreshold)
      {
        request(HarnessRequest::Kind::GalleryAnimation, 1);
      }
      else if (forward < -kKeyThreshold && galleryPreviousMoveForward_ >= -kKeyThreshold)
      {
        request(HarnessRequest::Kind::GalleryAnimation, -1);
      }
      galleryPreviousMoveRight_ = right;
      galleryPreviousMoveForward_ = forward;
    }

    // Right drag turns the camera round the target, the way the fly camera's
    // right drag turns its head.
    galleryYaw_ -= input.flyLookX * kRadiansPerPixel;
    galleryPitch_ = std::clamp(galleryPitch_ - input.flyLookY * kRadiansPerPixel, kPitchLowest, kPitchHighest);

    // The wheel zooms, unless it is over a panel.
    const bool overUi = input.pointerInWindow && harnessUiCovers(input.pointerX, input.pointerY);
    if (input.flySpeedSteps != 0 && !overUi)
    {
      const float scale = std::pow(kZoomStep, static_cast<float>(input.flySpeedSteps));
      galleryOrbitGoal_.distance = std::clamp(galleryOrbitGoal_.distance * scale, kMinimumDistance, kMaximumDistance);
      galleryOrbit_.distance = std::clamp(galleryOrbit_.distance * scale, kMinimumDistance, kMaximumDistance);
    }

    // A new selection, from the keys, the panel or the runtime: leave the
    // overview and glide to it.
    if (galleryView_.selected != galleryFramedIndex_)
    {
      galleryShowingAll_ = false;
      aimGalleryCamera(false);
    }

    const float glide = 1.0f - std::exp(-std::max(deltaSeconds, 0.0f) * kGlideRate);
    galleryOrbit_.target.x += (galleryOrbitGoal_.target.x - galleryOrbit_.target.x) * glide;
    galleryOrbit_.target.y += (galleryOrbitGoal_.target.y - galleryOrbit_.target.y) * glide;
    galleryOrbit_.target.z += (galleryOrbitGoal_.target.z - galleryOrbit_.target.z) * glide;
    // Distance glides in proportion, so a pull back from a crab to the whole
    // shelf takes as long as one from the shelf to a crab.
    galleryOrbit_.distance *= std::pow(galleryOrbitGoal_.distance / std::max(galleryOrbit_.distance, 0.001f), glide);
    placeGalleryCamera();
  }

} // namespace orphen::harness
