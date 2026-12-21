#pragma once

// The object gallery: every entity type the current scene has spawned, stood
// in a row on an empty floor and posed by its own animations, for looking at
// one thing at a time. PC-only; nothing in the original corresponds to it.
//
// It owns everything it touches, so opening it leaves the scene exactly as it
// was:
//
//   * its own EntityPool, so FUN_00229c40 initialises each type from its real
//     descriptor without taking a slot from the scene;
//   * its own EntityModelStore, whose texture cache starts as a copy of the
//     scene's and has the lineup's types bound into it on top. The copy is
//     what keeps a model that reaches past its own sheet -- a map page in
//     slots 0..9, a boot bind at 32 and up -- finding what it finds in the
//     scene. Binding into the scene's own cache instead would shift where the
//     scene's later spawns land;
//   * its own pose filters.
//
// What it runs is the animation half only: FUN_00225bc8 to pick an animation,
// FUN_00225c90 to walk its timeline, and FUN_0020d618 with FUN_0020d188's
// filter to pose it. No behaviour handler runs, so nothing moves, turns or
// spawns children -- what is on the shelf is the model and its animation
// table, the way the type's descriptor builds it.
//
// The cache is the game's: 14 slots for the default bank and 16 for the alt.
// A scene's own types fitted on hardware, so they fit here; one that does not
// draws untextured and says so in its note rather than evicting anything.

#include "harness/object_gallery_view.h"
#include "ported/entity/entity_pool.h"
#include "ported/model/psc3_skeleton.h"
#include "runtime/entity_model_store.h"
#include "runtime/scene_object_view.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace orphen::ported::entity
{
  class MapPropDescriptorTable;
}

namespace orphen::port
{

  class ObjectGallery
  {
  public:
    struct Sources
    {
      const orphen::harness::SceneResourceProvider *sceneResources = nullptr;
      std::filesystem::path discRoot;
      const orphen::ported::entity::EntityDescriptorTable *descriptors = nullptr;
      const orphen::ported::entity::MapPropDescriptorTable *mapProps = nullptr;
      int stageBank = 0;
      const orphen::ported::resource::TextureSlotCache *sceneTextures = nullptr;
      // The noun the entity tree shows for a type.
      std::function<std::string(std::int32_t)> nameForType;
      std::string sceneName;
    };

    ObjectGallery();
    ~ObjectGallery();
    ObjectGallery(const ObjectGallery &) = delete;
    ObjectGallery &operator=(const ObjectGallery &) = delete;

    // Builds the lineup in the order given. Types with nothing to draw are
    // left off and listed in view().skipped.
    void build(const Sources &sources, const std::vector<std::int32_t> &typeIds);

    // One simulation step's worth of animation for every playing item, then
    // the poses. Runs at the simulation rate so the timelines play at the
    // speed they do in the game.
    void step(std::uint32_t frameTicks);

    const SceneObjectViewList &objectViews() const { return views_; }
    const orphen::harness::GalleryView &view() const { return view_; }
    const orphen::ported::resource::TextureSlotCache &textureSlots() const { return store_.textureSlots(); }
    bool empty() const { return items_.empty(); }

    void select(int index);
    void selectRelative(int delta);
    // False when the type is not on the shelf.
    bool selectType(std::int32_t typeId);
    // The selected item's controls.
    void cycleAnimation(int delta);
    void togglePlaying();
    void stepOnce();
    void restartAnimation();

  private:
    struct Item
    {
      std::int32_t typeId = 0;
      std::size_t slot = 0;
      EntityModelBinding *binding = nullptr;
      orphen::ported::model::EntityPoseFilter filter;
      bool playing = true;
      bool stepRequested = false;
      // Snap the filter on the next pose, as FUN_0020c810 does for an entity
      // that was not drawn last frame: the first pose of the gallery, and a
      // restart, should not ease in from wherever the filter was.
      bool snapPose = true;
      orphen::harness::GalleryItemView view;
    };

    void selectAnimation(Item &item, int animation);
    void pose(Item &item, std::uint32_t frameTicks, bool advance);
    void measure(Item &item, float &minX, float &maxX, float &minY, float &maxY, float &minZ,
                 float &maxZ) const;
    void publish();

    EntityModelStore store_;
    std::unique_ptr<orphen::ported::entity::EntityPool> pool_;
    std::vector<Item> items_;
    SceneObjectViewList views_;
    orphen::harness::GalleryView view_;
  };

} // namespace orphen::port
