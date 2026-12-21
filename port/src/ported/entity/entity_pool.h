#pragma once

#include "ported/entity/entity_descriptor_table.h"
#include "ported/entity/original_entity.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>
#include <functional>

namespace orphen::ported::model
{
  struct EntityBoneOverrides;
}

namespace orphen::ported::entity
{

  // The original's entity pool: DAT_0058beb0, 256 slots, and the per-slot status
  // array DAT_005a96b0 that begins immediately after it.
  // See analyzed/entity_pool_and_descriptors.c.
  constexpr std::size_t kEntitySlotCount = 256;

  // FUN_00265dc0(10, 0xF6). Slot 0 is the lead player and 1..9 are reserved for
  // the party and system entities; scripts only ever allocate from [10, 256).
  constexpr std::size_t kFirstScriptSlot = 10;
  constexpr std::size_t kScriptSlotCount = 0xF6;

  // **Slot 1 is the camera.** FUN_00228e28:203-210 builds it at boot: type
  // 0xFFFF, position zeroed, and +0x4C/+0x50 pinned to -60 so the floor never
  // touches it. Those writes are spelled as the globals DAT_0058c088,
  // DAT_0058c0a8..b0 and DAT_0058c0d4/d8, which are exactly this slot's +0x00,
  // +0x20..+0x28 and +0x4C/+0x50.
  //
  // That matters well beyond the camera: **DAT_0058c0a8 is the sound
  // listener** FUN_00267a80 measures against, so it *is* slot 1's position. A
  // script cue aimed at selector 1 therefore plays at the listener -- distance
  // zero, full volume, dead centre. That is the engine's idiom for "this sound
  // is not positional", and s01_e012 uses it for the storm's thunder and for
  // Volcan's sword. Leave the slot empty and every one of those cues is
  // measured from the world origin instead, and the thunder is dropped as out
  // of range the moment the camera pulls back for the establishing shot.
  constexpr std::size_t kCameraSlot = 1;
  // The type FUN_00228e28 stamps on it, and the floor it pins.
  constexpr std::uint16_t kCameraSlotType = 0xFFFF;
  constexpr float kCameraSlotGroundHeight = -60.0f;

  // Script opcodes use this index to mean "the entity most recently selected or
  // spawned" (puGpffffb0d4) rather than a real slot.
  constexpr std::uint32_t kCurrentEntityIndex = 0x100;

  // DAT_005a96b0 values.
  enum class SlotStatus : std::int8_t
  {
    Free = 0,
    ScriptSpawned = 1, // FUN_00229c40 with a positive type id
    Allocated = -1,    // reserved by FUN_00265dc0, or a negative type id
  };

  class EntityPool
  {
  public:
    EntityPool() { reset(); }

    // FUN_0022a418 clears slots 10..255 on every map load and leaves slot 0
    // alone, because slot 0 is rebuilt separately from its own descriptor.
    void reset();

    // Entity +0x168..+0x191, the 42 per-bone override modes, live *inside* the
    // 0x1D8-byte slot in the original -- so every FUN_00267e78(entity, 0x1d8)
    // clears them along with the rest of the struct. The port keeps them in a
    // side table instead (EntityBoneOverrides, so the mode byte and the pose it
    // selects stay together), and a side table does not get cleared by
    // assigning a fresh OriginalEntity. Point the pool at it and the two go
    // back to sharing a lifetime.
    //
    // Without this a slot inherits the previous occupant's overrides:
    // FUN_002cdb28 drives bones {3,4,5,6} on every type 0x62, and s01_e012's
    // close-up head lands in a slot one of them vacated, so its jaw -- bones
    // 3..7 of grp_001f -- collapsed onto the skull.
    //
    // Only the mode bytes share the slot's lifetime. The poses they select are
    // DAT_004A7E00, outside the slot, and survive a release on hardware; a
    // snapshot restore (the Equip screen's) depends on that.
    void setBoneOverrideTable(orphen::ported::model::EntityBoneOverrides *table,
                              std::size_t count);

    OriginalEntity &slot(std::size_t index) { return slots_[index]; }
    const OriginalEntity &slot(std::size_t index) const { return slots_[index]; }
    SlotStatus status(std::size_t index) const { return status_[index]; }
    // DAT_005A96B0 is a plain byte array in the original and FUN_00213EF0
    // writes it directly, without releasing anything: the area map hides most
    // of the pool for the duration and puts the bytes back on the way out.
    // Nothing else in the port should reach for this -- use releaseSlot.
    void setStatus(std::size_t index, SlotStatus status) { status_[index] = status; }
    static constexpr std::size_t slotCount() { return kEntitySlotCount; }

    OriginalEntity &leadPlayer() { return slots_[0]; }
    const OriginalEntity &leadPlayer() const { return slots_[0]; }

    // FUN_00265dc0: linear scan for a free slot in [start, start + count),
    // marking it Allocated. Returns kEntitySlotCount when the pool is full.
    std::size_t FUN_00265dc0_allocate_slot(std::size_t start, std::size_t count);

    // FUN_00265e28: allocate from the script range and initialise, unless the
    // type id is negative.
    std::size_t FUN_00265e28_allocate_and_initialize(std::int32_t typeId,
                                                     const EntityDescriptorTable &descriptors);

    // FUN_00229c40: clear the slot and fill it from the type descriptor. When the
    // descriptor cannot be resolved -- no executable loaded, or an id streamed
    // with the map -- the slot is still initialised, but keeps default collision
    // dimensions and records modelIndex -1 so callers can say so rather than
    // silently drawing a wrong-sized box.
    void FUN_00229c40_initialize(std::size_t index,
                                 std::int32_t typeId,
                                 const EntityDescriptorTable &descriptors);

    // FUN_00265ec0, used by the map-load clear.
    void releaseSlot(std::size_t index);

    // FUN_00265EC0:0x00265F30-0x00265F54, what the scene owns of a teardown:
    //
    //   if (entity->+0x02 & 0x8000) {
    //     psGpffffb79c = entity;
    //     (*DAT_0032536C)(9);       // the scene module, mode 9
    //     FUN_0025B9A8();           // select it, run script header word 4
    //   }
    //
    // The pool does not own the script, so the runtime installs this and
    // FUN_00265ec0_destroy_entity calls it with the slot still intact. Empty in
    // harnesses with no scene, where the bit is never set.
    using TeardownHook = std::function<void(std::size_t)>;
    void setFUN_0025b9a8_teardownHook(TeardownHook hook) { teardownHook_ = std::move(hook); }
    const TeardownHook &teardownHook() const { return teardownHook_; }

    // Opcode 0xB0's three FUN_00267da0(.., .., 0x1D8) copies through a stack
    // buffer: the two slots trade all 472 bytes. That includes +0x168, which
    // the port keeps in the bone-override side table, so the mode bytes swap
    // with the struct. The poses they select are DAT_004A7E00, outside the
    // slot, and stay where they are -- as do the status bytes, which the
    // original does not touch.
    void swapSlots(std::size_t first, std::size_t second);

    // FUN_00244B40, opcode 0xBD method 0x75: park an entity or wake it, by
    // negating both its type id and its DAT_005A96B0 byte. Mode 2 parks (type
    // made negative, status 1 -> -1), mode 1 wakes (both made positive again);
    // any other mode does nothing. A parked slot keeps all of its state but is
    // neither ticked nor drawn, because FUN_00239CE0 and FUN_0020C5A8 both
    // want the byte above zero. A battle scene parks the cast of a later
    // cutscene this way at init -- s14_e004 parks Cleo, Majic, its three
    // enemies and the 0x93 -- so they stand invisible where they will appear.
    void FUN_00244b40_park(std::size_t index, std::int32_t mode);

    // Iteration helper for rendering and reporting: every slot currently holding
    // a script-spawned entity.
    template <typename Visitor>
    void forEachScriptSpawned(Visitor &&visitor) const
    {
      for (std::size_t index = kFirstScriptSlot; index < kEntitySlotCount; ++index)
      {
        if (status_[index] != SlotStatus::Free)
        {
          visitor(index, slots_[index]);
        }
      }
    }

    // The same walk for passes that update the entity rather than read it --
    // the per-frame animation advance, which the original runs inside its own
    // pool walk.
    template <typename Visitor>
    void forEachScriptSpawnedMutable(Visitor &&visitor)
    {
      for (std::size_t index = kFirstScriptSlot; index < kEntitySlotCount; ++index)
      {
        if (status_[index] != SlotStatus::Free)
        {
          visitor(index, slots_[index]);
        }
      }
    }

    // Slots 1..255, which is what FUN_0020c5a8's draw walk and FUN_00239ce0's
    // tick cover between them -- the reserved band below kFirstScriptSlot is not
    // always empty. FUN_0022a418 builds slot 4 (the player's bandana) by hand,
    // and it has a model, a behavior and a bone palette like anything else.
    template <typename Visitor>
    void forEachActiveMutable(Visitor &&visitor)
    {
      for (std::size_t index = 1; index < kEntitySlotCount; ++index)
      {
        if (status_[index] != SlotStatus::Free)
        {
          visitor(index, slots_[index]);
        }
      }
    }

    template <typename Visitor>
    void forEachActive(Visitor &&visitor) const
    {
      for (std::size_t index = 1; index < kEntitySlotCount; ++index)
      {
        if (status_[index] != SlotStatus::Free)
        {
          visitor(index, slots_[index]);
        }
      }
    }

    std::size_t scriptSpawnedCount() const;

    // Harness bookkeeping, not part of the original: every positive type id
    // FUN_00229c40 has initialised since the last reset, in first-seen order.
    // The object gallery builds its lineup from it, so a type the scene spawned
    // and released again still shows up.
    const std::vector<std::int32_t> &typesInitializedSinceReset() const { return typesInitialized_; }

    // Mirrors FUN_00267e78(entity, 0x1d8) over the half of the slot the port
    // stores outside OriginalEntity. No-op until the table is installed, which
    // keeps the pool usable in harnesses that have no skeleton at all. Public
    // for FUN_00243d18, whose restore loop zeroes +0x168..+0x191 -- exactly
    // this table -- on every party member it hands back to the field.
    void clearBoneOverrides(std::size_t index);

  private:

    std::array<OriginalEntity, kEntitySlotCount> slots_{};
    std::array<SlotStatus, kEntitySlotCount> status_{};
    orphen::ported::model::EntityBoneOverrides *boneOverrides_ = nullptr;
    std::size_t boneOverrideCount_ = 0;
    TeardownHook teardownHook_;
    std::vector<std::int32_t> typesInitialized_;
  };

} // namespace orphen::ported::entity
