#include "runtime/object_gallery.h"

#include "ported/entity/actor_frame_update.h"
#include "ported/entity/map_prop_descriptor_table.h"
#include "ported/model/entity_animation.h"
#include "ported/original_frame_timing.h"
#include "ported/psm2/psm2_uv_animation.h"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <limits>
#include <sstream>

namespace orphen::port
{

  namespace
  {
    namespace entity = orphen::ported::entity;
    namespace model = orphen::ported::model;

    // Space left between neighbours on the shelf, in game units (a metre).
    constexpr float kShelfGap = 0.6f;
    // Every item faces the same way, toward the camera's default heading. The
    // viewer starts looking along +y, so the front of a model faces -y.
    constexpr float kShelfFacing = -1.5707964f;
    // A type with no geometry to measure still gets a place this wide.
    constexpr float kMinimumHalfWidth = 0.25f;

    std::string hex4(std::int32_t value)
    {
      std::ostringstream out;
      out << std::hex << std::uppercase;
      out.width(4);
      out.fill('0');
      out << (static_cast<std::uint32_t>(value) & 0xFFFFu);
      return out.str();
    }
  } // namespace

  ObjectGallery::ObjectGallery() = default;
  ObjectGallery::~ObjectGallery() = default;

  void ObjectGallery::build(const Sources &sources, const std::vector<std::int32_t> &typeIds)
  {
    items_.clear();
    views_.clear();
    view_ = {};
    view_.scene = sources.sceneName;

    store_.initialize(sources.sceneResources, sources.discRoot, sources.descriptors);
    store_.setMapPropTable(sources.mapProps, sources.stageBank);
    if (sources.sceneTextures != nullptr)
    {
      store_.mutableTextureSlots().copySlotsFrom(*sources.sceneTextures);
    }
    pool_ = std::make_unique<entity::EntityPool>();

    const auto nameOf = [&](std::int32_t typeId) {
      return sources.nameForType ? sources.nameForType(typeId) : std::string();
    };
    const auto skip = [&](std::int32_t typeId, const std::string &reason) {
      std::string name = nameOf(typeId);
      view_.skipped.push_back(hex4(typeId) + (name.empty() ? "" : " " + name) + ": " + reason);
    };

    std::size_t nextSlot = entity::kFirstScriptSlot;
    for (const std::int32_t typeId : typeIds)
    {
      if (typeId <= 0)
      {
        continue;
      }
      if (nextSlot >= entity::kEntitySlotCount)
      {
        skip(typeId, "the gallery's pool is full");
        continue;
      }
      if (sources.descriptors == nullptr)
      {
        skip(typeId, "no descriptor table (is SLUS_200.11 on the disc root?)");
        continue;
      }

      // FUN_00229c40, the same initialisation a script spawn gets, so scale,
      // depth bias and the +0x02/+0x08 flags come from the real descriptor.
      pool_->FUN_00229c40_initialize(nextSlot, typeId, *sources.descriptors);
      auto &spawned = pool_->slot(nextSlot);
      if ((spawned.descriptorFlags02 & 0x0200u) != 0)
      {
        // FUN_0020c5a8 never poses these: FUN_0020f3e0 draws them as camera-
        // facing sprites, which need the game camera's view space.
        skip(typeId, "sprite strip, drawn by the billboard pass");
        continue;
      }
      EntityModelBinding *binding = store_.bindingForTypeId(static_cast<std::uint32_t>(spawned.effectiveTypeId()));
      if (binding == nullptr || binding->model == nullptr)
      {
        skip(typeId, binding != nullptr && !binding->diagnostic.empty() ? binding->diagnostic : "no model");
        continue;
      }

      Item item;
      item.typeId = typeId;
      item.slot = nextSlot++;
      item.binding = binding;
      item.filter.reset();
      item.view.typeId = typeId;
      item.view.name = nameOf(typeId);
      item.view.meshId = binding->meshId;
      item.view.textureId = binding->textureId;
      item.view.textureSlot = binding->textureSlot;
      item.view.animationCount = binding->model->animationCount;
      if (binding->textureId != 0 && binding->textureSlot < 0)
      {
        item.view.note = "no texture slot left in its bank";
      }
      else if (binding->model->animationTableOffset == 0)
      {
        item.view.note = "no animation table";
      }
      items_.push_back(std::move(item));
    }

    // Pose each one at the origin to measure it.
    struct Extent
    {
      float minX, maxX, minY, maxY, minZ, maxZ;
      float width() const { return maxX - minX; }
      float depth() const { return maxY - minY; }
    };
    std::vector<Extent> extents(items_.size());
    float footprint = 0.0f;
    float widest = 0.0f;
    for (std::size_t index = 0; index < items_.size(); ++index)
    {
      Item &item = items_[index];
      auto &placed = pool_->slot(item.slot);
      placed.positionX20 = 0.0f;
      placed.positionZ24 = 0.0f;
      placed.positionY28 = 0.0f;
      placed.facingRadians5c = kShelfFacing;
      selectAnimation(item, 0);
      pose(item, orphen::ported::kNominalFrameTicks, true);
      Extent &extent = extents[index];
      measure(item, extent.minX, extent.maxX, extent.minY, extent.maxY, extent.minZ, extent.maxZ);
      // Pad anything too small to see into a place of its own.
      extent.minX = std::min(extent.minX, -kMinimumHalfWidth);
      extent.maxX = std::max(extent.maxX, kMinimumHalfWidth);
      extent.minY = std::min(extent.minY, -kMinimumHalfWidth);
      extent.maxY = std::max(extent.maxY, kMinimumHalfWidth);
      footprint += (extent.width() + kShelfGap) * (extent.depth() + kShelfGap);
      widest = std::max(widest, extent.width());
    }

    // Then shelve them in rows, front to back, each row filled left to right
    // in list order -- so stepping through the list walks along a row and then
    // back to the next. Rows are made wider than the shelf is deep, because the
    // camera looks along them from the front.
    const float rowWidth = std::max(widest, std::sqrt(footprint) * 1.6f);
    float rowFront = 0.0f;
    float rowDepth = 0.0f;
    float cursorX = 0.0f;
    float shelfMinX = 0.0f, shelfMaxX = 0.0f, shelfMaxY = 0.0f, tallest = 0.0f;
    std::vector<std::size_t> rowStart{0};
    for (std::size_t index = 0; index < items_.size(); ++index)
    {
      const Extent &extent = extents[index];
      if (cursorX > 0.0f && cursorX + extent.width() > rowWidth)
      {
        rowFront += rowDepth + kShelfGap * 2.0f;
        rowDepth = 0.0f;
        cursorX = 0.0f;
        rowStart.push_back(index);
      }
      auto &placed = pool_->slot(items_[index].slot);
      placed.positionX20 = cursorX - extent.minX;
      placed.positionZ24 = rowFront - extent.minY;
      cursorX += extent.width() + kShelfGap;
      rowDepth = std::max(rowDepth, extent.depth());
    }
    rowStart.push_back(items_.size());

    // Centre each row on x = 0, then describe everything where it ended up.
    for (std::size_t row = 0; row + 1 < rowStart.size(); ++row)
    {
      const std::size_t first = rowStart[row];
      const std::size_t last = rowStart[row + 1];
      if (first == last)
      {
        continue;
      }
      const float left = pool_->slot(items_[first].slot).positionX20 + extents[first].minX;
      const float right = pool_->slot(items_[last - 1].slot).positionX20 + extents[last - 1].maxX;
      const float shift = -0.5f * (left + right);
      for (std::size_t index = first; index < last; ++index)
      {
        pool_->slot(items_[index].slot).positionX20 += shift;
      }
    }
    for (std::size_t index = 0; index < items_.size(); ++index)
    {
      Item &item = items_[index];
      const Extent &extent = extents[index];
      const auto &placed = pool_->slot(item.slot);
      const float x = placed.positionX20;
      const float y = placed.positionZ24;
      const float height = std::max(extent.maxZ - extent.minZ, 0.2f);
      item.view.centre = {x + (extent.minX + extent.maxX) * 0.5f, y + (extent.minY + extent.maxY) * 0.5f,
                          (extent.minZ + extent.maxZ) * 0.5f};
      item.view.radius = std::max(kMinimumHalfWidth, 0.5f * std::sqrt(extent.width() * extent.width() +
                                                                       extent.depth() * extent.depth() +
                                                                       height * height));
      item.view.labelAt = {x, y, extent.maxZ + std::clamp(item.view.radius * 0.15f, 0.03f, 0.3f)};
      shelfMinX = std::min(shelfMinX, x + extent.minX);
      shelfMaxX = std::max(shelfMaxX, x + extent.maxX);
      shelfMaxY = std::max(shelfMaxY, y + extent.maxY);
      tallest = std::max(tallest, extent.maxZ);

      // Start over from the first frame now that it stands where it will stay.
      selectAnimation(item, 0);
      item.snapPose = true;
      pose(item, orphen::ported::kNominalFrameTicks, true);
    }

    const float shelfWidth = shelfMaxX - shelfMinX;
    view_.lineupCentre = {0.5f * (shelfMinX + shelfMaxX), 0.5f * shelfMaxY, 0.5f * tallest};
    view_.lineupRadius = std::max(1.0f, 0.5f * std::sqrt(shelfWidth * shelfWidth + shelfMaxY * shelfMaxY));
    view_.lineupHalfWidth = std::max(1.0f, 0.5f * shelfWidth);
    view_.lineupHalfDepth = std::max(0.5f, 0.5f * shelfMaxY);
    view_.lineupHeight = tallest;
    view_.selected = 0;

    std::cout << "[gallery] " << sources.sceneName << ": " << items_.size() << " types on the shelf";
    if (!view_.skipped.empty())
    {
      std::cout << ", " << view_.skipped.size() << " left off";
    }
    std::cout << '\n';
    for (const auto &item : items_)
    {
      std::cout << "[gallery]   " << hex4(item.typeId) << ' ' << item.view.name << "  grp_" << hex4(item.view.meshId)
                << " tex_" << hex4(item.view.textureId) << " slot " << item.view.textureSlot << ", "
                << item.view.animationCount << " animations, radius " << item.view.radius;
      if (!item.view.note.empty())
      {
        std::cout << "  (" << item.view.note << ')';
      }
      std::cout << '\n';
    }
    for (const auto &line : view_.skipped)
    {
      std::cout << "[gallery]   left off " << line << '\n';
    }
    publish();
  }

  void ObjectGallery::selectAnimation(Item &item, int animation)
  {
    auto &placed = pool_->slot(item.slot);
    entity::FUN_00225bc8_set_animation(placed, static_cast<std::uint16_t>(animation));
    item.view.animation = animation;
  }

  void ObjectGallery::pose(Item &item, std::uint32_t frameTicks, bool advance)
  {
    auto &placed = pool_->slot(item.slot);
    const model::Psc3Model &shape = *item.binding->model;

    if (advance)
    {
      model::FUN_00225c90_advance_animation(placed, shape, frameTicks);
      // FUN_0020C810:209-211, the entity's own copy of the UV script, picked
      // by slot & 3 the way FUN_00229F88 picks it.
      if (item.binding->hasUvAnimation())
      {
        orphen::ported::psm2::FUN_00225940_step_uv_animation(item.binding->uvAnimation[item.slot & 3u], frameTicks);
      }
    }

    model::PoseFilterInputs inputs;
    inputs.blendRatio1c8 = placed.animationBlend13c;
    inputs.smoothRate1cc = model::FUN_0020c810_smoothing_rate(shape, shape.blob, placed.animationA0);
    inputs.frameTicks = frameTicks;
    if (item.snapPose)
    {
      inputs.skipSmoothing1fe = true;
      inputs.wasCulled1fd = true;
      item.snapPose = false;
    }
    else
    {
      inputs.skipSmoothing1fe = (placed.halfword08 & 0x0200) != 0;
    }

    const model::Matrix4 root = model::FUN_0020cdc0_entity_root(
        {placed.positionX20, placed.positionZ24, placed.positionY28}, placed.facingRadians5c, placed.rotationX154,
        placed.rotationY158, placed.scale14c, placed.scaleZ150);

    SceneObjectView objectView;
    objectView.slot = item.slot;
    objectView.typeId = placed.typeId00;
    objectView.modelIndex = placed.modelIndex;
    objectView.position = {placed.positionX20, placed.positionZ24, placed.positionY28};
    objectView.worldOrigin = {root[12], root[13], root[14]};
    objectView.facingRadians = placed.facingRadians5c;
    objectView.radius = placed.radius54;
    objectView.height = placed.height58;
    objectView.descriptorResolved = placed.modelIndex >= 0;
    // Fade and the hit tint are behaviour's to drive; on the shelf the model
    // is fully opaque and untinted. +0x134 of 3 would make it invisible.
    objectView.fadeLevel = 0;
    objectView.fadeColor138 = 0;
    objectView.depthBias133 = placed.depthBias133;
    objectView.overlayBucket08_40 = false;
    objectView.scale = placed.scale14c;
    objectView.scaleZ150 = placed.scaleZ150;
    objectView.rotationX154 = placed.rotationX154;
    objectView.rotationY158 = placed.rotationY158;
    objectView.model = &shape;
    objectView.textureSlot = item.binding->textureSlot;
    objectView.poseColumn = placed.poseColumnAc;
    if (item.binding->hasUvAnimation())
    {
      const auto &tracks = item.binding->uvAnimation[item.slot & 3u];
      for (std::size_t slot = 0; slot < objectView.uvAnimationOffsets.size(); ++slot)
      {
        objectView.uvAnimationOffsets[slot] =
            orphen::ported::psm2::uvOffsetForMaterialByte9(tracks, static_cast<std::uint8_t>(slot + 1u));
      }
    }
    objectView.bonePalette =
        model::FUN_0020d618_build_palette(shape, shape.blob, placed.poseColumnAc, root, item.filter, inputs, nullptr);
    objectView.drawDebugBox = false;

    // Stored back into the item's slot of views_ by publish().
    if (views_.size() <= static_cast<std::size_t>(&item - items_.data()))
    {
      views_.resize(items_.size());
    }
    views_[static_cast<std::size_t>(&item - items_.data())] = std::move(objectView);
  }

  // The posed model's extent around its own origin, in game space.
  void ObjectGallery::measure(Item &item, float &minX, float &maxX, float &minY, float &maxY, float &minZ,
                              float &maxZ) const
  {
    const std::size_t index = static_cast<std::size_t>(&item - items_.data());
    const auto &palette = views_[index].bonePalette;
    const model::Psc3Model &shape = *item.binding->model;
    const auto &placed = pool_->slot(item.slot);
    bool any = false;
    float bounds[6] = {std::numeric_limits<float>::max(), std::numeric_limits<float>::lowest(),
                       std::numeric_limits<float>::max(), std::numeric_limits<float>::lowest(),
                       std::numeric_limits<float>::max(), std::numeric_limits<float>::lowest()};
    if (!palette.empty())
    {
      for (const auto &vertex : shape.vertices)
      {
        const std::size_t bone = vertex.boneIndex < palette.size() ? vertex.boneIndex : 0u;
        const auto world = model::transformPoint(vertex.position, palette[bone]);
        const float point[3] = {world.x - placed.positionX20, world.y - placed.positionZ24,
                                world.z - placed.positionY28};
        for (int axis = 0; axis < 3; ++axis)
        {
          bounds[axis * 2] = std::min(bounds[axis * 2], point[axis]);
          bounds[axis * 2 + 1] = std::max(bounds[axis * 2 + 1], point[axis]);
        }
        any = true;
      }
    }
    if (!any)
    {
      minX = minY = -kMinimumHalfWidth;
      maxX = maxY = kMinimumHalfWidth;
      minZ = 0.0f;
      maxZ = 2.0f * kMinimumHalfWidth;
      return;
    }
    minX = bounds[0];
    maxX = bounds[1];
    minY = bounds[2];
    maxY = bounds[3];
    minZ = bounds[4];
    maxZ = bounds[5];
  }

  void ObjectGallery::step(std::uint32_t frameTicks)
  {
    for (auto &item : items_)
    {
      const bool advance = item.playing || item.stepRequested;
      item.stepRequested = false;
      pose(item, frameTicks, advance);
    }
    publish();
  }

  void ObjectGallery::publish()
  {
    view_.items.clear();
    view_.items.reserve(items_.size());
    for (auto &item : items_)
    {
      item.view.playing = item.playing;
      view_.items.push_back(item.view);
    }
  }

  void ObjectGallery::select(int index)
  {
    if (items_.empty())
    {
      return;
    }
    view_.selected = std::clamp(index, 0, static_cast<int>(items_.size()) - 1);
  }

  void ObjectGallery::selectRelative(int delta)
  {
    if (items_.empty())
    {
      return;
    }
    const int count = static_cast<int>(items_.size());
    view_.selected = ((view_.selected + delta) % count + count) % count;
  }

  bool ObjectGallery::selectType(std::int32_t typeId)
  {
    for (std::size_t index = 0; index < items_.size(); ++index)
    {
      if (items_[index].typeId == typeId)
      {
        view_.selected = static_cast<int>(index);
        return true;
      }
    }
    return false;
  }

  void ObjectGallery::cycleAnimation(int delta)
  {
    if (items_.empty())
    {
      return;
    }
    Item &item = items_[static_cast<std::size_t>(view_.selected)];
    const int count = item.view.animationCount;
    if (count <= 0)
    {
      return;
    }
    selectAnimation(item, ((item.view.animation + delta) % count + count) % count);
    // A paused item shows the new animation's first frame rather than holding
    // the old pose until play.
    if (!item.playing)
    {
      item.stepRequested = true;
    }
    publish();
  }

  void ObjectGallery::togglePlaying()
  {
    if (items_.empty())
    {
      return;
    }
    Item &item = items_[static_cast<std::size_t>(view_.selected)];
    item.playing = !item.playing;
    publish();
  }

  void ObjectGallery::stepOnce()
  {
    if (items_.empty())
    {
      return;
    }
    Item &item = items_[static_cast<std::size_t>(view_.selected)];
    item.playing = false;
    item.stepRequested = true;
    publish();
  }

  void ObjectGallery::restartAnimation()
  {
    if (items_.empty())
    {
      return;
    }
    Item &item = items_[static_cast<std::size_t>(view_.selected)];
    selectAnimation(item, item.view.animation);
    item.snapPose = true;
    item.stepRequested = true;
    publish();
  }

} // namespace orphen::port
