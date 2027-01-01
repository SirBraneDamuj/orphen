#include "ported/entity/original_quaris_boss.h"

#include "ported/battle/battle_tables.h"
#include "ported/battle/battle_target_markers.h"
#include "ported/camera/original_camera_path.h"
#include "ported/entity/actor_dispatch_table.h"
#include "ported/entity/battle_enemy_helpers.h"
#include "ported/entity/entity_pool.h"
#include "ported/entity/original_dust_pool.h"
#include "ported/entity/original_enemy_attack.h"
#include "ported/entity/original_hit_test.h"
#include "ported/entity/original_quaris_aura.h"
#include "ported/entity/original_quaris_camera.h"
#include "ported/entity/original_white_out.h"
#include "ported/model/psc3_skeleton.h"
#include "ported/render/original_frame_feedback.h"
#include "ported/render/original_light_table.h"
#include "ported/resource/character_stats.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <optional>

namespace orphen::ported::entity
{
  namespace
  {
    using namespace battle_enemy;
    using orphen::ported::model::FUN_00216690_wrap_angle;
    using orphen::ported::psm2::Vec3;
    namespace control = orphen::ported::battle::control;

    inline constexpr std::uint32_t kPTR_FUN_00326198_states = 0x00326198;
    inline constexpr std::size_t kStateCount = 13;

    inline constexpr float kTau = 6.283184051513672f;
    inline constexpr float kQuarterTurn = 1.570796012878418f;
    inline constexpr float kThreeQuarterTurn = 4.712388038635254f;  // 0x353ec4
    inline constexpr float kFifteenDegrees = 0.26179933547973633f;  // 0x353edc..f2c
    inline constexpr float kPitchRate = 0.0052359867841005325f;     // 0x353ee0..f34
    inline constexpr float kBobAmplitude = 0.17453289031982422f;    // 0x353f94
    inline constexpr float kBobRate = 0.026179933920502663f;        // 0x353f98
    inline constexpr float kOrbitRadius = 4.5f;
    inline constexpr float kShaftTop = 21.5f;
    inline constexpr float kShaftBottom = -16.5f;
    // +0x4C for everything here that is not meant to land.
    inline constexpr float kNoFloor = -56.0f;

    inline constexpr std::int32_t kPropBase = 0x272;
    inline constexpr std::int32_t kHitBodySpawnType = 0x280;
    inline constexpr std::int16_t kHitBodyType = 0xB0;
    inline constexpr std::int16_t kRubbleType = 0x190;
    inline constexpr std::int32_t kChargeType = 0x191;
    inline constexpr std::int32_t kDeathLimbType = 0x1C5;
    inline constexpr std::int32_t kBeamType = 0x1E4;
    inline constexpr std::int32_t kImpactType = 0x1E5;

    inline constexpr std::uint32_t kFlashTint = 0x14C8;
    inline constexpr std::int32_t kShieldTicks = 32000;
    inline constexpr std::uint16_t kRubbleEvery = 0x12C0;
    // +0x02 on a fragment whose parent was not shot: no hit test of its own.
    inline constexpr std::uint16_t kHarmless = 0x400;

    inline constexpr std::array<std::uint16_t, 13> kDAT_00326178_sequence{
        {7, 8, 10, 5, 7, 8, 10, 5, 7, 8, 10, 9, 7}};
    inline constexpr std::array<std::array<float, 2>, 5> kDAT_00326110_columns{
        {{{-3.708f, 3.458f}}, {{-1.26f, 0.349f}}, {{1.554f, -0.565f}}, {{-3.763f, -2.613f}},
         {{-2.001f, 3.954f}}}};
    inline constexpr std::size_t kBodyCount = 17;
    inline constexpr std::array<std::uint8_t, kBodyCount> kDAT_00326150_bodyBones{
        {33, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22}};
    inline constexpr std::array<std::uint8_t, 4> kDAT_00355488_rubbleProps{{0x0E, 0x0F, 0x10, 0x11}};
    inline constexpr std::array<std::uint8_t, 6> kDAT_00355490_targetProps{
        {0x12, 0x13, 0x14, 0x15, 0x16, 0x17}};
    inline constexpr std::array<std::uint8_t, 4> kDAT_00355498_unusedPlatforms{{0, 1, 2, 4}};
    inline constexpr std::array<std::int16_t, 6> kDAT_0034f120_jumpOrder{{8, 5, 7, 9, 3, 6}};
    inline constexpr std::array<std::uint16_t, 5> kDAT_0034f170_reloads{
        {0x2580, 0x2D00, 0x3480, 0x3C00, 0x4380}};

    inline constexpr std::size_t kPlatformCount = 10;
    // DAT_00326098. The heights are replaced by the map's own when the script
    // asks for the platforms (action 13), and stay replaced.
    std::array<Vec3, kPlatformCount> &DAT_00326098_platforms()
    {
      static std::array<Vec3, kPlatformCount> value{{{4.0f, 1.931f, 0.0f},
                                                     {2.039f, -1.909f, 0.0f},
                                                     {-4.258f, -0.598f, 0.0f},
                                                     {2.642f, 1.269f, 0.0f},
                                                     {-2.679f, 1.109f, 0.0f},
                                                     {-0.124f, -2.717f, 0.0f},
                                                     {-2.408f, -0.952f, 4.54f},
                                                     {-1.22f, -1.942f, 0.0f},
                                                     {0.525f, -1.002f, 0.0f},
                                                     {-0.621f, 1.733f, 0.0f}}};
      return value;
    }

    // What a 0x191 and the 0x1E4 it becomes keep at +0x198..+0x1AC.
    struct Shot
    {
      std::int32_t slot = -1;
      std::uint8_t bone = 0;
      Vec3 aim{};
      float across = 0.0f;
      bool atPlayer = false;
    };

    enum PlayerPhase : std::uint8_t
    {
      kStanding = 0,
      kJumping = 1,
      kLastPlatformGone = 3,
      kHanging = 4,
      kTouched = 5,
      kFalling = 7,
      kLanded = 9,
    };

    // DAT_0035543C. -1 is the original's null.
    struct Work
    {
      std::array<std::int32_t, kPlatformCount> platforms{};  // +0x000
      std::array<std::int32_t, 20> debris{};                 // +0x028
      std::array<std::int32_t, 30> targets{};                // +0x078
      std::array<std::int32_t, 50> fragments{};              // +0x0F0
      EnemyAttackRecords attacks{};                          // +0x1B8
      orphen::ported::resource::HitParameters rubbleHit{};   // +0x1C4
      std::array<Shot, 10> charges{};                        // +0x1C8
      std::array<Shot, 10> beams{};                          // +0x1F0
      std::array<std::int32_t, 10> impacts{};                // +0x218
      std::array<std::int32_t, kBodyCount> bodies{};         // +0x244
      std::array<std::int32_t, kBodyCount> limbs{};          // +0x288
      std::uint8_t playerPhase16f5 = kStanding;              // +0x16F5
      std::uint8_t jumpStep16f6 = 0;                         // +0x16F6
      std::int8_t playerLight16f8 = -1;                      // +0x16F8
      std::int8_t jumpIndex16f9 = 0;                         // +0x16F9
      orphen::ported::camera::Curve3 jump16fc{};             // +0x16FC
      std::int16_t platform1900 = 8;                         // +0x1900
      std::int32_t timer1904 = 0;                            // +0x1904
      std::array<bool, kPlatformCount> standing1908{};       // +0x1908
      std::uint8_t pulse1912 = 0;                            // +0x1912
      std::uint16_t hum1914 = 0;                             // +0x1914
      bool allocated = false;
    };
    Work &DAT_0035543c_work()
    {
      static Work value{};
      return value;
    }

    // The fight's words outside the block, which the init leaves alone.
    struct Globals
    {
      bool DAT_00355440_shieldUp = false;
      std::int32_t DAT_00355444_shieldTimer = 0;
      float fGpffffb4e0_ringHeight = 0.0f;
      bool bGpffffb4e4_ringWide = false;
      std::array<std::int8_t, 3> cGpffffb4e8_flashLights{{-1, -1, -1}};
      std::array<std::int16_t, 3> gp0xffffb4f0_flashTimers{};
      std::int8_t cGpffffb4f6_flashes = 0;
      std::uint16_t uGpffffb51c_rubbleTimer = 0;
      std::array<std::int8_t, 9> DAT_00326168_ringLights{{-1, -1, -1, -1, -1, -1, -1, -1, -1}};
    };
    Globals &globals()
    {
      static Globals value{};
      return value;
    }

    struct Boss
    {
      OriginalEntity &entity;
      std::size_t slot;
      const ActorEnvironment &environment;
      EntityPool &pool;
      Work &work;
      OriginalEntity &player;

      std::int32_t ticks() const { return static_cast<std::int32_t>(environment.frameTicks & 0xFFFFu); }
      float perFrame(float speed) const { return perTick(speed, environment); }
      OriginalEntity *at(std::int32_t index) const
      {
        return index >= 0 && static_cast<std::size_t>(index) < pool.slotCount()
                   ? &pool.slot(static_cast<std::size_t>(index))
                   : nullptr;
      }
      void destroy(std::int32_t &index) const
      {
        if (index >= 0)
        {
          FUN_00265ec0_destroy_entity(static_cast<std::size_t>(index), environment);
          index = -1;
        }
      }
      Vec3 bone(std::size_t index, const Vec3 &offset = {}) const
      {
        return environment.FUN_0020dc88_bone_point
                   ? environment.FUN_0020dc88_bone_point(slot, index, offset)
                   : Vec3{entity.positionX20, entity.positionZ24, entity.positionY28};
      }
      void camera(std::int16_t shot, std::int16_t sub, std::int16_t priority) const
      {
        FUN_002adf08_quaris_camera(shot, sub, priority, entity, environment);
      }
      void releaseCamera() const { camera(-1, 0, 0); }
      void shake(float magnitude, std::int16_t duration) const
      {
        if (environment.FUN_0022dcf0_shake_camera)
        {
          environment.FUN_0022dcf0_shake_camera(magnitude, duration);
        }
      }
      // FUN_00295A60: heard at full wherever it is.
      void cueAt(std::uint16_t id, const OriginalEntity &where) const
      {
        if (environment.FUN_00267d88_playSoundScaled)
        {
          environment.FUN_00267d88_playSoundScaled(id, where, -1);
        }
      }
      void cue(std::uint16_t id) const { cueAt(id, entity); }
      void writeControl(std::uint32_t offset, std::uint32_t width, std::uint32_t value) const
      {
        if (environment.DAT_0031d7b0_writePlayerControl)
        {
          environment.DAT_0031d7b0_writePlayerControl(offset, width, value);
        }
      }
      std::uint32_t readControl(std::uint32_t offset, std::uint32_t width) const
      {
        return environment.DAT_0031d7b0_readPlayerControl
                   ? environment.DAT_0031d7b0_readPlayerControl(offset, width)
                   : 0u;
      }
      // 0x0B parks the player's own control, 6 hands it back.
      void parkPlayer() const { writeControl(control::kPendingAction0e, 1, 0x0B); }
      void freePlayer() const { writeControl(control::kPendingAction0e, 1, 6); }
      void setScriptWork(std::size_t index, std::uint32_t value) const
      {
        if (environment.DAT_00355060_setScriptWork)
        {
          environment.DAT_00355060_setScriptWork(index, value);
        }
      }
      orphen::ported::render::LightTable::Slot *light(std::int32_t index) const
      {
        return index >= 0 && environment.DAT_00343888_lights != nullptr
                   ? &environment.DAT_00343888_lights->slot(static_cast<std::uint32_t>(index))
                   : nullptr;
      }
      std::int8_t claimLight() const
      {
        return environment.DAT_00343888_lights != nullptr
                   ? static_cast<std::int8_t>(
                         environment.DAT_00343888_lights->FUN_00266008_allocateFromThree())
                   : std::int8_t{-1};
      }
      void freeLight(std::int8_t &index) const
      {
        if (auto *entry = light(index))
        {
          entry->radius = 0.0f;
        }
        index = -1;
      }
      // FUN_0022DBC8 and FUN_0022DC68 on one platform's map faces.
      void showPlatform(std::size_t index, bool visible) const
      {
        if (environment.FUN_0022dbc8_show_map_primitives)
        {
          environment.FUN_0022dbc8_show_map_primitives(1u << index, visible);
        }
      }
      void setPlatformGround(std::size_t index, bool solid) const
      {
        if (environment.FUN_0022dc68_enable_map_terrain)
        {
          environment.FUN_0022dc68_enable_map_terrain(1u << index, solid);
        }
      }
      void dust(const Vec3 &at, float size, float jitterX, float jitterY, float radius,
                std::int16_t life, int outer, int inner) const
      {
        if (environment.DAT_00355a9c_dust != nullptr)
        {
          environment.DAT_00355a9c_dust->FUN_002198a0_spawn_script_ring(
              at.x, at.y, at.z, size, jitterX, jitterY, radius, life, outer, inner,
              environment.random);
        }
      }
      void dustTrail(const Vec3 &at, float size) const
      {
        if (environment.DAT_00355a9c_dust != nullptr)
        {
          environment.DAT_00355a9c_dust->FUN_00219fc8_spawn_script_scatter(
              at.x, at.y, at.z, size, 0.1f, 0.1f, 0x28, 2, environment.random);
        }
      }
      // FUN_002B3BB8.
      void twoRings(const OriginalEntity &at) const
      {
        const float x = at.positionX20;
        const float y = at.positionZ24;
        const float z = at.positionY28;
        dust({x, y, z - 0.5f}, 1.5f, 1.600000023841858f, 0.1f, 0.5f, 100, 5, 10);
        dust({x, y, z - 1.0f}, 2.0f, 0.8f, 1.0f, 0.8f, 200, 5, 5);
      }
    };

    // `(short)(timer - ticks)`, stored, and whether it went negative.
    bool expired(std::uint16_t &timer, std::int32_t ticks)
    {
      timer = static_cast<std::uint16_t>(static_cast<std::int32_t>(timer) - ticks);
      return static_cast<std::int16_t>(timer) < 0;
    }
    // The state timer is a whole word.
    bool stateExpired(Boss &b)
    {
      b.work.timer1904 -= b.ticks();
      return b.work.timer1904 < 0;
    }

    // FUN_002B22C0(0, entity): where it is, seen from the middle.
    float FUN_002b22c0_bearing(const OriginalEntity &entity)
    {
      return std::atan2(entity.positionZ24, entity.positionX20);
    }

    // FUN_002B3B40: ticks to climb from one height to another.
    std::int32_t FUN_002b3b40_travel(float from, float to, float speed)
    {
      return static_cast<std::int32_t>(std::sqrt((from - to) * (from - to)) / (speed / 1000.0f))
             << 5;
    }

    // FUN_002B3A80.
    float FUN_002b3a80_distance(const OriginalEntity &a, const OriginalEntity &b)
    {
      const float dx = a.positionX20 - b.positionX20;
      const float dy = a.positionZ24 - b.positionZ24;
      const float dz = a.positionY28 - b.positionY28;
      return std::sqrt(dx * dx + dy * dy + dz * dz);
    }

    // `(float)((rand % n) * 10)`.
    float tens(Boss &b, std::uint32_t n)
    {
      return static_cast<float>((roll(b.environment) % n) * 10u);
    }

    // FUN_002B2388.
    std::int8_t FUN_002b2388_box_hit(Boss &b, std::int32_t index, float side,
                                     const orphen::ported::resource::HitParameters &record)
    {
      OriginalEntity *piece = b.at(index);
      if (piece == nullptr || b.environment.hitTest == nullptr)
      {
        return 0;
      }
      const float half = side * 0.5f;
      const std::array<float, 6> box{
          {piece->positionX20 - half, piece->positionX20 + half, piece->positionZ24 - half,
           piece->positionZ24 + half, piece->positionY28 - half, piece->positionY28 + half}};
      return FUN_00215ac8_box_hit_test(*piece, static_cast<std::size_t>(index), box, record,
                                       *b.environment.hitTest);
    }

    // ------------------------------------------------------------ target marker

    // FUN_002B1B68. All twenty rows, the empty ones included: those name slot
    // 0, so this also drops the player's own +0x96 bit 0.
    void FUN_002b1b68_unmark_all(Boss &b)
    {
      auto *markers = b.environment.DAT_003253c0_markers;
      if (markers == nullptr)
      {
        return;
      }
      for (std::size_t index = 0; index < orphen::ported::battle::kMarkerCount; ++index)
      {
        const std::int32_t slot = markers->entry(index).slot02;
        markers->FUN_00248040_unmark(b.pool, slot);
      }
    }

    // FUN_002B1BD8.
    void FUN_002b1bd8_mark(Boss &b, std::int32_t slot)
    {
      auto &markers = *b.environment.DAT_003253c0_markers;
      const OriginalEntity *entity = b.at(slot);
      if (entity == nullptr || static_cast<std::int16_t>(entity->staggerTimer12a) < 1 ||
          (entity->collisionFlags0c & 0x1000u) == 0)
      {
        return;
      }
      for (std::size_t index = 0; index < orphen::ported::battle::kMarkerCount; ++index)
      {
        if (markers.entry(index).slot02 == slot)
        {
          return;
        }
      }
      for (std::size_t index = 0; index < orphen::ported::battle::kMarkerCount; ++index)
      {
        if (markers.entry(index).kind00 == 0)
        {
          markers.FUN_00247f28_mark(b.pool, slot, static_cast<std::int16_t>(index), 2, 0);
          return;
        }
      }
    }

    // FUN_002B1C90: rubble whenever it is on screen, every fourth body of the
    // egg while the shield is down. With nothing to aim at he faces the egg.
    void FUN_002b1c90_service_markers(Boss &b)
    {
      auto *markers = b.environment.DAT_003253c0_markers;
      if (markers == nullptr)
      {
        return;
      }
      for (std::size_t index = 0; index < orphen::ported::battle::kMarkerCount; ++index)
      {
        const std::int32_t slot = markers->entry(index).slot02;
        const OriginalEntity *marked = slot != 0 ? b.at(slot) : nullptr;
        if (marked != nullptr && ((marked->collisionFlags0c & 0x1000u) == 0 ||
                                  static_cast<std::int16_t>(marked->staggerTimer12a) < 1))
        {
          markers->FUN_00248040_unmark(b.pool, slot);
        }
      }
      if (0 < static_cast<std::int16_t>(b.entity.staggerTimer12a))
      {
        for (const std::int32_t target : b.work.targets)
        {
          FUN_002b1bd8_mark(b, target);
        }
        for (std::size_t index = 0; index < kBodyCount; index += 4)
        {
          const std::int32_t body = b.work.bodies[index];
          if (body < 0)
          {
            continue;
          }
          if (globals().DAT_00355440_shieldUp)
          {
            markers->FUN_00248040_unmark(b.pool, body);
          }
          else
          {
            FUN_002b1bd8_mark(b, body);
          }
        }
      }
      for (std::size_t index = 0; index < orphen::ported::battle::kMarkerCount; ++index)
      {
        if (0 < markers->entry(index).kind00)
        {
          return;
        }
      }
      b.player.facingRadians5c = FUN_0023a4b8_bearing(b.player, b.entity);
    }

    // -------------------------------------------------------------- the camera

    // FUN_002B1E90: the two passes get a shot of their own while the egg is
    // where it can be seen.
    void FUN_002b1e90_watch_pass(Boss &b)
    {
      const float dx = b.entity.positionX20 - b.player.positionX20;
      const float dy = b.entity.positionZ24 - b.player.positionZ24;
      // FUN_0023A7D8: 0 is straight up, pi straight down.
      const float steepness =
          std::atan2(std::sqrt(dx * dx + dy * dy), b.entity.positionY28 - b.player.positionY28);
      if (b.work.playerPhase16f5 == kStanding && 0 <= b.work.platform1900)
      {
        FUN_002b1c90_service_markers(b);
      }

      const std::uint16_t clip = b.entity.animationA0;
      if (b.entity.state60 == 8 || b.entity.state60 == 9)
      {
        const bool rising = b.entity.state60 == 8;
        if (clip != (rising ? 0x0B : 0x0C))
        {
          return;
        }
        const bool inView =
            rising ? !(steepness < 2.530726909637451f) && !(2.7925262451171875f < steepness)
                   : 0.34906578063964844f < steepness && !(0.6981315612792969f < steepness);
        if (inView)
        {
          b.camera(1, rising ? 1 : 2, 3);
        }
        else if (DAT_0035546c_quarisCameraShot() == 1)
        {
          b.releaseCamera();
        }
        return;
      }
      if (b.entity.state60 != 4 && b.entity.state60 != 5)
      {
        return;
      }
      const float distance = FUN_002b3a80_distance(b.player, b.entity);
      if (clip == 3 ? b.entity.positionY28 < b.player.positionY28
                    : clip != 5 || b.player.positionY28 < b.entity.positionY28)
      {
        return;
      }
      if (distance < 5.0f)
      {
        b.camera(5, 4, 3);
      }
      else if (distance < 14.0f)
      {
        b.camera(5, clip == 3 ? 1 : 2, 3);
      }
    }

    // ------------------------------------------------------ rubble and platforms

    // FUN_002B2EF0.
    template <std::size_t N>
    std::int32_t *freeEntry(std::array<std::int32_t, N> &list)
    {
      for (std::int32_t &entry : list)
      {
        if (entry < 0)
        {
          return &entry;
        }
      }
      return nullptr;
    }

    // The part FUN_002B2BC0 and FUN_002B3320 share: a lump of platform thrown
    // out from `from`, its scale on top of `smallest`.
    void throwRubble(Boss &b, OriginalEntity &piece, std::uint8_t prop, const OriginalEntity &from,
                     float smallest)
    {
      piece.animationA0 = 1;
      piece.facingRadians5c = (tens(b, 36) * kTau) / 360.0f;
      piece.fadeRamp62 = static_cast<std::uint16_t>((roll(b.environment) % 3u + 1u) * 0xC80u);
      const float reach = tens(b, 20) / 100.0f;
      const float lift = tens(b, 5) / 100.0f;
      piece.positionX20 = from.positionX20 + reach * std::cos(piece.facingRadians5c);
      piece.positionZ24 = from.positionZ24 + reach * std::sin(piece.facingRadians5c);
      piece.positionY28 = from.positionY28 + lift;
      const float scale =
          static_cast<float>(roll(b.environment) % 50u) / 100.0f + smallest;
      piece.modelTypeId15c = static_cast<std::int16_t>(kPropBase + prop);
      piece.typeId00 = kRubbleType;
      piece.groundHeight4c = kNoFloor;
      piece.previousGroundHeight50 = kNoFloor;
      piece.flags06 = static_cast<std::uint16_t>(piece.flags06 & 0xFFEFu);
      piece.scale14c = scale;
      piece.scaleZ150 = scale;
    }

    // FUN_002B2BC0: twenty pieces out of a platform that has just broken.
    void FUN_002b2bc0_spawn_debris(Boss &b, const OriginalEntity &platform)
    {
      for (std::int32_t &entry : b.work.debris)
      {
        const std::uint8_t prop = kDAT_00355488_rubbleProps[roll(b.environment) & 3u];
        const std::size_t made = allocate(kPropBase + prop, b.environment);
        entry = -1;
        if (made >= kEntitySlotCount)
        {
          continue;
        }
        OriginalEntity &piece = b.pool.slot(made);
        throwRubble(b, piece, prop, platform, 0.30000001192092896f);
        piece.quarisRise198 = static_cast<std::int16_t>(roll(b.environment) % 30u + 60u);
        piece.quarisAcross19c = static_cast<std::int16_t>((roll(b.environment) % 3u) * 10u);
        entry = static_cast<std::int32_t>(made);
      }
    }

    // FUN_002B3320: what a shot piece of rubble breaks into.
    void FUN_002b3320_spawn_fragments(Boss &b, const OriginalEntity &from, std::int32_t count)
    {
      for (std::int32_t index = 0; index < count; ++index)
      {
        const std::uint8_t prop = kDAT_00355488_rubbleProps[roll(b.environment) & 3u];
        std::int32_t *entry = freeEntry(b.work.fragments);
        if (entry == nullptr)
        {
          return;
        }
        const std::size_t made = allocate(kPropBase + prop, b.environment);
        if (made >= kEntitySlotCount)
        {
          continue;
        }
        OriginalEntity &piece = b.pool.slot(made);
        throwRubble(b, piece, prop, from, 1.0f);
        piece.halfword04 = static_cast<std::uint16_t>(piece.halfword04 & 0xFFEFu);
        piece.descriptorFlags02 = from.descriptorFlags02;
        piece.quarisRise198 = static_cast<std::int16_t>(roll(b.environment) % 30u + 30u);
        piece.quarisAcross19c = static_cast<std::int16_t>((roll(b.environment) % 3u) * 30u);
        *entry = static_cast<std::int32_t>(made);
      }
    }

    // FUN_002B2F48: one piece of rubble every 150 frames while it circles.
    void FUN_002b2f48_spawn_target(Boss &b)
    {
      std::uint16_t &timer = globals().uGpffffb51c_rubbleTimer;
      timer = static_cast<std::uint16_t>(static_cast<std::int32_t>(timer) - b.ticks());
      if (0 < static_cast<std::int16_t>(timer))
      {
        return;
      }
      timer = kRubbleEvery;
      if (b.entity.state60 != 7 && b.entity.state60 != 10)
      {
        return;
      }
      const std::int32_t type = kPropBase + kDAT_00355490_targetProps[roll(b.environment) % 6u];
      std::int32_t *entry = freeEntry(b.work.targets);
      if (entry == nullptr)
      {
        return;
      }
      const std::size_t made = allocate(type, b.environment);
      if (made >= kEntitySlotCount)
      {
        return;
      }
      OriginalEntity &piece = b.pool.slot(made);
      piece.animationA0 = 1;
      piece.facingRadians5c = (tens(b, 36) * kTau) / 360.0f;
      const float drop = tens(b, 20) / 100.0f;
      piece.positionX20 = b.entity.positionX20 - 1.0f;
      piece.positionZ24 = b.entity.positionZ24 - 1.0f;
      piece.positionY28 = (b.player.positionY28 - 5.0f) - drop;
      const float scale = static_cast<float>(roll(b.environment) % 50u) / 100.0f + 0.5f;
      piece.modelTypeId15c = static_cast<std::int16_t>(type);
      piece.typeId00 = kRubbleType;
      piece.descriptorFlags02 = 0x3000;
      piece.halfword04 = static_cast<std::uint16_t>(piece.halfword04 & 0xFFEFu);
      piece.flags06 = static_cast<std::uint16_t>(piece.flags06 & 0xFFEFu);
      piece.battleFlags96 = static_cast<std::uint8_t>(piece.battleFlags96 | 1u);
      piece.groundHeight4c = kNoFloor;
      piece.previousGroundHeight50 = kNoFloor;
      piece.radius54 = 0.25f;
      piece.hitVolumeRadius11c = 0.25f;
      piece.height58 = 0.5f;
      piece.hitVolumeHeight120 = 0.5f;
      piece.scale14c = scale;
      piece.scaleZ150 = scale;

      // FUN_0025BA98: the prop's own stat row. Its first halfword becomes the
      // element of every piece of rubble's hit, and its hit points the reaction.
      const HitTestEnvironment *tables = b.environment.hitTest;
      const auto row = tables != nullptr && tables->uGpffffadf4_objectStats != nullptr
                           ? tables->uGpffffadf4_objectStats->FUN_0025ba98_record(
                                 tables->DAT_00355208_mapPropBank, static_cast<std::int16_t>(type))
                           : std::nullopt;
      if (row.has_value())
      {
        const auto signedByte = [](std::uint8_t value)
        { return static_cast<std::uint16_t>(static_cast<std::int16_t>(static_cast<std::int8_t>(value))); };
        b.work.rubbleHit.flags = static_cast<std::uint16_t>(row->halfword00);
        b.work.rubbleHit.powerBonus = 0;
        b.work.rubbleHit.reaction = row->byte06;
        piece.attackPower12c = signedByte(row->byte07);
        piece.staggerTimer12a = signedByte(row->byte06);
        piece.maxHitPoints128 = signedByte(row->byte06);
      }
      piece.quarisRise198 = static_cast<std::int16_t>(roll(b.environment) % 10u + 2u);
      piece.quarisLife19c =
          FUN_002b3b40_travel(piece.positionY28, 9.5f, static_cast<float>(piece.quarisRise198));
      *entry = static_cast<std::int32_t>(made);
    }

    // FUN_002B23F8: a broken platform playing its break and going.
    void FUN_002b23f8_step_platform(Boss &b, std::int32_t &entry)
    {
      OriginalEntity &platform = *b.at(entry);
      if (platform.animationA0 == 0)
      {
        FUN_00225bc8_set_animation(platform, 1);
        platform.fadeRamp62 = 0x2580;
        platform.flags06 = static_cast<std::uint16_t>(platform.flags06 & 0xFFEFu);
        platform.halfword04 = static_cast<std::uint16_t>(platform.halfword04 | 1u);
        platform.state60 = 0;
      }
      if (platform.state60 != 0)
      {
        return;
      }
      if ((platform.flags06 & 1u) == 0)
      {
        platform.fadeRamp62 = countdown(platform.fadeRamp62, b.environment);
        if (platform.fadeRamp62 != 0)
        {
          platform.desiredDeltaY38 += b.perFrame(50.0f);
          return;
        }
      }
      b.destroy(entry);
    }

    // FUN_002B24D8.
    void FUN_002b24d8_step_debris(Boss &b, std::int32_t &entry)
    {
      OriginalEntity &piece = *b.at(entry);
      if (expired(piece.fadeRamp62, b.ticks()) || (piece.collisionFlags0c & 0x4006u) != 0)
      {
        b.destroy(entry);
        return;
      }
      const float across = b.perFrame(static_cast<float>(piece.quarisAcross19c));
      piece.desiredDeltaX30 = across * std::cos(piece.facingRadians5c);
      piece.desiredDeltaZ34 = across * std::sin(piece.facingRadians5c);
      piece.desiredDeltaY38 += b.perFrame(static_cast<float>(piece.quarisRise198));
      b.dustTrail({piece.positionX20, piece.positionZ24, piece.positionY28 - 0.20000000298023224f},
                  (piece.scale14c * 30.0f) / 100.0f);
    }

    // FUN_002B2640.
    void FUN_002b2640_step_target(Boss &b, std::int32_t &entry)
    {
      OriginalEntity &piece = *b.at(entry);
      bool gone = false;
      const auto shatter = [&b, &piece, &gone]()
      {
        FUN_002b3320_spawn_fragments(
            b, piece, static_cast<std::int32_t>(roll(b.environment) % 5u) + 5);
        gone = true;
      };
      const std::int32_t left = piece.quarisLife19c - b.ticks();
      if (left < 0)
      {
        piece.descriptorFlags02 = kHarmless;
        shatter();
      }
      piece.quarisLife19c = left;
      if ((piece.collisionFlags0c & 0x4006u) != 0)
      {
        piece.descriptorFlags02 = kHarmless;
        shatter();
      }
      if ((piece.collisionFlags0c & 0xE0u) != 0)
      {
        piece.descriptorFlags02 = kHarmless;
        shatter();
      }
      if (piece.pendingDamageBe != 0)
      {
        b.cueAt(0x15C, piece);
        const std::int8_t light = b.claimLight();
        if (light >= 0)
        {
          Globals &shared = globals();
          for (std::size_t index = 0; index < shared.cGpffffb4e8_flashLights.size(); ++index)
          {
            if (shared.cGpffffb4e8_flashLights[index] >= 0)
            {
              continue;
            }
            shared.cGpffffb4e8_flashLights[index] = light;
            shared.gp0xffffb4f0_flashTimers[index] = 0;
            ++shared.cGpffffb4f6_flashes;
            auto &slot = *b.light(light);
            slot.radius = 0.1f;
            slot.red = 200;
            slot.green = 200;
            slot.blue = 200;
            slot.x = piece.positionX20;
            slot.y = piece.positionZ24;
            slot.z = piece.positionY28;
            break;
          }
        }
        // It now hurts whoever is not on the side that shot it.
        const OriginalEntity *striker = b.at(piece.lastAttackerSlotCc);
        const std::uint16_t side = striker != nullptr ? striker->descriptorFlags02 : std::uint16_t{0};
        piece.descriptorFlags02 = (side & 0x1001u) != 0   ? 0x1000
                                  : (side & 0x2008u) != 0 ? 0x2000
                                                          : 0x3000;
        FUN_002b2388_box_hit(b, entry, 1.5f, b.work.rubbleHit);
        shatter();
      }
      if (gone)
      {
        b.shake(0.1f, 300);
        b.twoRings(piece);
        if (b.environment.DAT_003253c0_markers != nullptr)
        {
          b.environment.DAT_003253c0_markers->FUN_00248040_unmark(b.pool, entry);
        }
        b.destroy(entry);
        return;
      }
      piece.desiredDeltaY38 += b.perFrame(static_cast<float>(piece.quarisRise198));
    }

    // FUN_002B28F8.
    void FUN_002b28f8_step_fragment(Boss &b, std::int32_t &entry)
    {
      OriginalEntity &piece = *b.at(entry);
      if (expired(piece.fadeRamp62, b.ticks()) || (piece.collisionFlags0c & 0x4006u) != 0 ||
          (piece.collisionFlags0c & 0xE0u) != 0 ||
          ((piece.descriptorFlags02 & kHarmless) == 0 &&
           FUN_002b2388_box_hit(b, entry, 1.0f, b.work.rubbleHit) != 0))
      {
        b.destroy(entry);
        return;
      }
      const float across = b.perFrame(static_cast<float>(piece.quarisAcross19c));
      piece.desiredDeltaX30 = across * std::cos(piece.facingRadians5c);
      piece.desiredDeltaZ34 = across * std::sin(piece.facingRadians5c);
      piece.desiredDeltaY38 += b.perFrame(static_cast<float>(piece.quarisRise198));
      b.dustTrail({piece.positionX20, piece.positionZ24, piece.positionY28 - 0.30000001192092896f},
                  0.30000001192092896f);
    }

    // FUN_002B2A88.
    void FUN_002b2a88_step_pieces(Boss &b)
    {
      for (std::int32_t &entry : b.work.platforms)
      {
        const OriginalEntity *platform = b.at(entry);
        if (platform != nullptr && (platform->halfword08 & 1u) == 0)
        {
          FUN_002b23f8_step_platform(b, entry);
        }
      }
      for (std::int32_t &entry : b.work.debris)
      {
        if (entry >= 0)
        {
          FUN_002b24d8_step_debris(b, entry);
        }
      }
      for (std::int32_t &entry : b.work.targets)
      {
        if (OriginalEntity *piece = b.at(entry))
        {
          piece->halfword04 = static_cast<std::uint16_t>(
              b.work.playerPhase16f5 == kStanding ? piece->halfword04 | 1u
                                                  : piece->halfword04 & 0xFFFEu);
          FUN_002b2640_step_target(b, entry);
        }
      }
      for (std::int32_t &entry : b.work.fragments)
      {
        if (entry >= 0)
        {
          FUN_002b28f8_step_fragment(b, entry);
        }
      }
    }

    // FUN_002B36A0.
    void FUN_002b36a0_break_platform(Boss &b, std::size_t index)
    {
      if (b.work.playerPhase16f5 == kJumping)
      {
        return;
      }
      b.showPlatform(index, false);
      b.setPlatformGround(index, false);
      OriginalEntity *platform = b.at(b.work.platforms[index]);
      if (platform == nullptr)
      {
        return;
      }
      platform->halfword08 = static_cast<std::uint16_t>(platform->halfword08 & 0xFFFEu);
      FUN_002b2bc0_spawn_debris(b, *platform);
      b.shake(0.1f, 300);
      b.twoRings(*platform);
    }

    // FUN_002B2128: the egg coming within 1.5 of the platform he stands on.
    void FUN_002b2128_hit_platform(Boss &b)
    {
      if (b.work.platform1900 < 0)
      {
        return;
      }
      const auto index = static_cast<std::size_t>(b.work.platform1900);
      const OriginalEntity *platform = b.at(b.work.platforms[index]);
      // FUN_002B3AF0 answers 99 for one that is gone.
      if (platform == nullptr || !(FUN_002b3a80_distance(*platform, b.entity) < 1.5f))
      {
        return;
      }
      b.cue(0x155);
      b.shake(0.1f, 500);
      FUN_002b36a0_break_platform(b, index);
      if (b.work.playerPhase16f5 != kJumping)
      {
        b.work.jumpStep16f6 = 0;
        b.work.playerPhase16f5 = kJumping;
      }
    }

    // FUN_002B37E8, action 13: the script has floated the platforms up. Read
    // their heights, and clear away the four he never lands on.
    void FUN_002b37e8_settle_platforms(Boss &b)
    {
      if (!b.environment.DAT_003556e0_collisionGroup ||
          b.environment.DAT_003556e0_collisionGroup(0) == nullptr)
      {
        return;
      }
      auto &places = DAT_00326098_platforms();
      for (std::size_t index = 0; index < kPlatformCount; ++index)
      {
        if (const auto *group = b.environment.DAT_003556e0_collisionGroup(index))
        {
          places[index].z = group->translation.z;
        }
        if (OriginalEntity *platform = b.at(b.work.platforms[index]))
        {
          platform->positionX20 = places[index].x;
          platform->positionZ24 = places[index].y;
          platform->positionY28 = places[index].z;
          platform->groundHeight4c = places[index].z;
        }
      }
      for (const std::uint8_t index : kDAT_00355498_unusedPlatforms)
      {
        b.work.standing1908[index] = false;
        b.destroy(b.work.platforms[index]);
        b.showPlatform(index, false);
        b.setPlatformGround(index, false);
      }
    }

    // FUN_002B3930: every platform rocking, and hidden once it is more than a
    // unit over his head.
    void FUN_002b3930_bob_platforms(Boss &b)
    {
      if (b.entity.state60 == 1 || !b.environment.DAT_003556e0_collisionGroup)
      {
        return;
      }
      for (std::size_t index = 0; index < kPlatformCount; ++index)
      {
        auto *group = b.environment.DAT_003556e0_collisionGroup(index);
        if (group == nullptr)
        {
          continue;
        }
        b.showPlatform(index, b.work.standing1908[index] &&
                                  !(b.player.positionY28 + 1.0f < group->translation.z));
        float &phase = (index & 1u) == 0 ? group->rotationPhase68.x : group->rotationPhase68.y;
        float &angle = (index & 1u) == 0 ? group->rotation.x : group->rotation.y;
        angle = FUN_00216690_wrap_angle(std::sin(phase) * kBobAmplitude);
        // A plain OR, not the 0x7D opcode's: a group the transform pass has just
        // marked 0xFF stays 0xFF, and so moves every other frame.
        group->dirty5a =
            static_cast<std::int8_t>(static_cast<std::uint8_t>(group->dirty5a) | 2u);
        phase += static_cast<float>(b.ticks()) * kBobRate * 0.03125f;
      }
    }

    // ------------------------------------------------------------- the egg's body

    // FUN_002B1400: carry the hit bodies, and the egg's own light.
    void FUN_002b1400_carry_bodies(Boss &b)
    {
      if (!b.work.allocated || b.entity.state60 == 0)
      {
        return;
      }
      for (std::size_t index = 0; index < kBodyCount; ++index)
      {
        if (OriginalEntity *body = b.at(b.work.bodies[index]))
        {
          const Vec3 point = b.bone(kDAT_00326150_bodyBones[index]);
          body->positionX20 = point.x;
          body->positionZ24 = point.y;
          body->positionY28 = point.z;
        }
      }
      if (auto *light = b.light(b.entity.lightSlot195))
      {
        const Vec3 point = b.bone(0x15);
        light->x = point.x;
        light->y = point.y;
        light->z = point.z;
        light->red = 0xFF;
        light->green = 100;
        light->blue = 0x32;
      }
    }

    // FUN_002B1308: hand on the first hit any of them took. The shield stops
    // one that carries an element; one that carries none goes through.
    void FUN_002b1308_collect_hits(Boss &b)
    {
      if (!b.work.allocated || b.entity.state60 == 12 || b.entity.state60 == 6)
      {
        return;
      }
      for (std::int32_t &entry : b.work.bodies)
      {
        OriginalEntity *body = b.at(entry);
        if (body == nullptr)
        {
          continue;
        }
        if (static_cast<std::int16_t>(b.entity.staggerTimer12a) < 1)
        {
          if (b.environment.DAT_003253c0_markers != nullptr)
          {
            b.environment.DAT_003253c0_markers->FUN_00248040_unmark(b.pool, entry);
          }
          b.destroy(entry);
          continue;
        }
        if (body->pendingDamageBe == 0)
        {
          continue;
        }
        const bool stopped = globals().DAT_00355440_shieldUp && body->hitFlagsC2 != 0;
        if (!stopped && b.entity.pendingDamageBe == 0)
        {
          b.entity.freezeTimerBd = body->freezeTimerBd;
          b.entity.pendingDamageBe = body->pendingDamageBe;
          b.entity.hitFlagsC2 = body->hitFlagsC2;
        }
        body->pendingDamageBe = 0;
        body->hitFlagsC2 = 0;
      }
    }

    // FUN_002B21C0: with no platform left, the egg's own tip is what gets him.
    void FUN_002b21c0_touch_player(Boss &b)
    {
      OriginalEntity *tip = b.at(b.work.bodies[0]);
      if (b.work.playerPhase16f5 != kHanging || tip == nullptr || b.environment.hitTest == nullptr)
      {
        return;
      }
      FUN_00215e48_clear_hit_set(*tip);
      tip->attackPower12c = b.entity.attackPower12c;
      const std::array<float, 6> box{{tip->positionX20 - 0.25f, tip->positionX20 + 0.25f,
                                      tip->positionZ24 - 0.25f, tip->positionZ24 + 0.25f,
                                      tip->positionY28, tip->positionY28 + 0.5f}};
      if (FUN_00215ac8_box_hit_test(*tip, static_cast<std::size_t>(b.work.bodies[0]), box,
                                    b.work.attacks.record[0], *b.environment.hitTest) != 0 &&
          b.player.pendingDamageBe != 0)
      {
        b.shake(0.1f, 500);
        b.work.playerPhase16f5 = kTouched;
      }
    }

    // ------------------------------------------------------------------- lights

    // FUN_002B4E18.
    void FUN_002b4e18_claim_lights(Boss &b)
    {
      Globals &shared = globals();
      for (std::int8_t &entry : shared.DAT_00326168_ringLights)
      {
        const std::int8_t index = b.claimLight();
        if (auto *light = b.light(index))
        {
          entry = index;
          shared.fGpffffb4e0_ringHeight = -9.0f;
          light->radius = 4.0f;
          light->z = -9.0f;
          light->alpha = 1;
        }
      }
      shared.cGpffffb4e8_flashLights.fill(-1);
      shared.gp0xffffb4f0_flashTimers.fill(0);
      shared.cGpffffb4f6_flashes = 0;
      if (b.environment.DAT_00343888_lights != nullptr)
      {
        const auto index = static_cast<std::int8_t>(
            b.environment.DAT_00343888_lights->FUN_00266050_allocateFromZero());
        if (auto *light = b.light(index))
        {
          b.work.playerLight16f8 = index;
          light->radius = 1.0f;
          light->alpha = 1;
        }
      }
    }

    // FUN_002B4F68. The ring's nine are left burning for the scene to reset.
    void FUN_002b4f68_release_lights(Boss &b)
    {
      b.freeLight(b.work.playerLight16f8);
      for (std::int8_t &entry : globals().cGpffffb4e8_flashLights)
      {
        b.freeLight(entry);
      }
      b.freeLight(b.entity.lightSlot195);
      auto *markers = b.environment.DAT_003253c0_markers;
      if (markers == nullptr)
      {
        return;
      }
      for (std::size_t index = 0; index < orphen::ported::battle::kMarkerCount; ++index)
      {
        const std::int32_t slot = markers->entry(index).slot02;
        if (slot != 0)
        {
          markers->FUN_00248040_unmark(b.pool, slot);
        }
      }
    }

    // FUN_002B4B10: one on Orphen, a ring of nine climbing the shaft, and the
    // flashes where rubble was shot.
    void FUN_002b4b10_step_lights(Boss &b)
    {
      Globals &shared = globals();
      if (auto *light = b.light(b.work.playerLight16f8))
      {
        light->x = b.player.positionX20;
        light->y = b.player.positionZ24;
        light->z = b.player.positionY28;
        light->red = 0xFF;
        light->green = 0xFF;
        light->blue = 100;
      }
      const float reach = shared.bGpffffb4e4_ringWide ? 8.800000190734863f : 5.800000190734863f;
      // Forty radians apart, not degrees. The original never converts it.
      float angle = 0.0f;
      for (const std::int8_t index : shared.DAT_00326168_ringLights)
      {
        if (auto *light = b.light(index))
        {
          light->red = 0xFF;
          light->green = 0xFF;
          light->blue = 0x80;
          light->x = reach * std::cos(angle);
          light->y = reach * std::sin(angle);
          light->z = shared.fGpffffb4e0_ringHeight;
        }
        angle += 40.0f;
      }
      shared.fGpffffb4e0_ringHeight += b.perFrame(250.0f);
      if (b.player.positionY28 < shared.fGpffffb4e0_ringHeight && b.work.pulse1912 == 0)
      {
        b.cueAt(0x15D, b.player);
        b.work.pulse1912 = 1;
      }
      if (19.0f <= shared.fGpffffb4e0_ringHeight)
      {
        ++b.work.pulse1912;
        if (2 < b.work.pulse1912)
        {
          b.work.pulse1912 = 0;
        }
        shared.bGpffffb4e4_ringWide = !shared.bGpffffb4e4_ringWide;
        shared.fGpffffb4e0_ringHeight = -9.0f;
      }
      if (shared.cGpffffb4f6_flashes <= 0)
      {
        return;
      }
      for (std::size_t index = 0; index < shared.cGpffffb4e8_flashLights.size(); ++index)
      {
        std::int8_t &entry = shared.cGpffffb4e8_flashLights[index];
        auto *light = b.light(entry);
        if (light == nullptr)
        {
          continue;
        }
        std::int16_t &age = shared.gp0xffffb4f0_flashTimers[index];
        age = static_cast<std::int16_t>(age + b.ticks());
        if (age < 0x640)
        {
          light->radius = (static_cast<float>(age) / 1600.0f) * 1.5f;
        }
        else
        {
          b.freeLight(entry);
          --shared.cGpffffb4f6_flashes;
        }
      }
    }

    // FUN_002B4A90.
    void FUN_002b4a90_step_shield(Boss &b)
    {
      Globals &shared = globals();
      if (b.entity.state60 == 0x0B)
      {
        return;
      }
      if (!shared.DAT_00355440_shieldUp)
      {
        shared.DAT_00355444_shieldTimer -= b.ticks();
        if (shared.DAT_00355444_shieldTimer < 0)
        {
          shared.DAT_00355444_shieldTimer = 0;
          shared.DAT_00355440_shieldUp = true;
          b.cue(0x15B);
        }
      }
      if ((b.entity.collisionFlags0c & 0x1000u) != 0 && shared.DAT_00355440_shieldUp &&
          b.environment.DAT_00355de0_quarisAura != nullptr)
      {
        b.environment.DAT_00355de0_quarisAura->FUN_002b4130_step(b.slot, b.environment);
      }
    }

    // ---------------------------------------------------------------- the beams

    // FUN_002B5078: where a shot is going. Him, or a piece of targeted rubble.
    Vec3 FUN_002b5078_aim(Boss &b, bool atPlayer)
    {
      const auto *markers = b.environment.DAT_003253c0_markers;
      if (!atPlayer && markers != nullptr)
      {
        std::array<const OriginalEntity *, orphen::ported::battle::kMarkerCount> found{};
        std::uint32_t count = 0;
        for (std::size_t index = 0; index < orphen::ported::battle::kMarkerCount; ++index)
        {
          const std::int32_t slot = markers->entry(index).slot02;
          const OriginalEntity *marked = slot != 0 ? b.at(slot) : nullptr;
          if (marked != nullptr && marked->typeId00 != kHitBodyType)
          {
            found[count++] = marked;
          }
        }
        if (count != 0)
        {
          const OriginalEntity &chosen = *found[roll(b.environment) % count];
          return Vec3{chosen.positionX20, chosen.positionZ24, chosen.positionY28};
        }
      }
      return Vec3{b.player.positionX20, b.player.positionZ24, b.player.positionY28};
    }

    // FUN_002B5190: how many shots, and how long until the next volley, by how
    // much of it is left. Only once it is nearly dead does it always aim at him.
    void FUN_002b5190_arm_volley(Boss &b, std::uint8_t kind)
    {
      OriginalEntity &entity = b.entity;
      if (entity.quarisVolley1c4 != 0)
      {
        return;
      }
      entity.quarisShots1c6 = 0;
      entity.quarisVolley1c4 = 1;
      entity.quarisKind1c5 = kind;
      const auto tenths = static_cast<std::uint8_t>(static_cast<std::int32_t>(
          (static_cast<float>(static_cast<std::int16_t>(entity.staggerTimer12a)) /
           static_cast<float>(static_cast<std::int16_t>(entity.maxHitPoints128))) *
          10.0f));
      std::uint8_t tier = 0;
      std::uint8_t shots = 0;
      if (tenths <= 1)
      {
        tier = 4;
        shots = 10;
      }
      else if (tenths <= 3)
      {
        tier = 3;
        shots = 6;
      }
      else if (tenths <= 7)
      {
        tier = tenths <= 5 ? 2 : 1;
        shots = tier;
      }
      entity.quarisShotLimit1c7 = shots;
      const std::uint32_t rest = 4u - tier;
      entity.quarisAtPlayer1c8 =
          rest == 0 || roll(b.environment) % rest == 0 ? std::uint8_t{1} : std::uint8_t{0};
      entity.quarisReload1b0 = kDAT_0034f170_reloads[rest];
    }

    // FUN_002B55B0.
    void FUN_002b55b0_spawn_charge(Boss &b, float across, std::uint8_t bone, const Vec3 &aim,
                                   bool atPlayer)
    {
      for (Shot &entry : b.work.charges)
      {
        if (entry.slot >= 0)
        {
          continue;
        }
        const std::size_t made = allocate(kChargeType, b.environment);
        if (made >= kEntitySlotCount)
        {
          return;
        }
        entry = Shot{static_cast<std::int32_t>(made), bone, aim, across, atPlayer};
        OriginalEntity &glow = b.pool.slot(made);
        FUN_00225bc8_set_animation(glow, 0);
        glow.positionX20 = across;
        glow.positionZ24 = 0.0f;
        glow.positionY28 = 0.0f;
        glow.halfword04 = 0x111;
        glow.halfword08 = static_cast<std::uint16_t>(glow.halfword08 | 0x80u);
        glow.descriptorFlags02 = 0x2000;
        glow.attachBone194 = static_cast<std::int8_t>(bone);
        glow.parentSlot192 = static_cast<std::int16_t>(b.slot);
        glow.groundHeight4c = b.entity.groundHeight4c;
        glow.previousGroundHeight50 = b.entity.groundHeight4c;
        glow.attackPower12c = b.entity.attackPower12c;
        glow.scale14c = 0.05000000074505806f;
        glow.scaleZ150 = 0.05000000074505806f;
        glow.fadeRamp62 = 0;
        return;
      }
    }

    // FUN_002B5880.
    void FUN_002b5880_spawn_beam(Boss &b, const Shot &charge)
    {
      for (Shot &entry : b.work.beams)
      {
        if (entry.slot >= 0)
        {
          continue;
        }
        const std::size_t made = allocate(kBeamType, b.environment);
        if (made >= kEntitySlotCount)
        {
          return;
        }
        entry = charge;
        entry.slot = static_cast<std::int32_t>(made);
        OriginalEntity &beam = b.pool.slot(made);
        FUN_00225bc8_set_animation(beam, 2);
        beam.halfword04 = 0x119;
        beam.halfword08 = static_cast<std::uint16_t>(beam.halfword08 | 0x80u);
        beam.attackPower12c = b.entity.attackPower12c;
        beam.fadeRamp62 = 0;
        beam.groundHeight4c = b.entity.groundHeight4c;
        beam.previousGroundHeight50 = b.entity.groundHeight4c;
        beam.descriptorFlags02 = b.entity.descriptorFlags02;
        beam.scale14c = 1.0f;
        beam.scaleZ150 = 1.0f;
        return;
      }
    }

    // FUN_002B5C40.
    void FUN_002b5c40_spawn_impact(Boss &b, const OriginalEntity &beam, const Vec3 &at)
    {
      std::int32_t *entry = freeEntry(b.work.impacts);
      const std::size_t made =
          entry != nullptr ? allocate(kImpactType, b.environment) : kEntitySlotCount;
      if (made >= kEntitySlotCount)
      {
        return;
      }
      *entry = static_cast<std::int32_t>(made);
      OriginalEntity &burst = b.pool.slot(made);
      FUN_00225bc8_set_animation(burst, 1);
      burst.halfword04 = 0x119;
      burst.positionX20 = at.x;
      burst.positionZ24 = at.y;
      burst.positionY28 = at.z;
      burst.attackPower12c = beam.attackPower12c;
      burst.fadeRamp62 = 0;
      burst.descriptorFlags02 = beam.descriptorFlags02;
      burst.groundHeight4c = beam.groundHeight4c;
      burst.previousGroundHeight50 = beam.groundHeight4c;
      burst.scale14c = 2.0f;
      burst.scaleZ150 = 2.0f;
    }

    // FUN_002B5730.
    void FUN_002b5730_step_charge(Boss &b, Shot &charge)
    {
      OriginalEntity *glow = b.at(charge.slot);
      if (glow == nullptr || (glow->flags06 & 1u) == 0)
      {
        return;
      }
      if (glow->animationA0 == 0)
      {
        FUN_00225bc8_set_animation(*glow, 1);
      }
      else if (glow->animationA0 == 1)
      {
        FUN_002b5880_spawn_beam(b, charge);
        b.cueAt(0x15F, *glow);
        FUN_00225bc8_set_animation(*glow, 2);
      }
      else if (glow->animationA0 == 2)
      {
        b.destroy(charge.slot);
      }
    }

    // FUN_002B59D8: stretched from the arm to the target every frame.
    void FUN_002b59d8_step_beam(Boss &b, Shot &shot)
    {
      OriginalEntity *beam = b.at(shot.slot);
      if (beam == nullptr)
      {
        return;
      }
      const Vec3 from = b.bone(shot.bone, Vec3{shot.across, 0.0f, 0.0f});
      beam->positionX20 = from.x;
      beam->positionZ24 = from.y;
      beam->positionY28 = from.z;
      Vec3 to = shot.aim;
      if (shot.atPlayer)
      {
        to.z += 0.30000001192092896f;
      }
      const float dx = to.x - from.x;
      const float dy = to.y - from.y;
      const float dz = to.z - from.z;
      const float flat = dx * dx + dy * dy;
      beam->facingRadians5c = std::atan2(dy, dx);
      beam->rotationX154 = FUN_00216690_wrap_angle(std::atan2(std::sqrt(flat), dz));
      beam->scaleZ150 = std::sqrt(flat + dz * dz);
      if (beam->animationA0 == 2)
      {
        if ((beam->flags06 & 1u) != 0)
        {
          FUN_00225bc8_set_animation(*beam, 0);
          FUN_002b5c40_spawn_impact(b, *beam, to);
        }
        return;
      }
      beam->fadeRamp62 = static_cast<std::uint16_t>(beam->fadeRamp62 + b.ticks());
      if (0x140 < static_cast<std::int16_t>(beam->fadeRamp62))
      {
        b.destroy(shot.slot);
      }
    }

    // FUN_002B5D40.
    void FUN_002b5d40_step_impact(Boss &b, std::int32_t &entry)
    {
      OriginalEntity *burst = b.at(entry);
      if (burst == nullptr)
      {
        return;
      }
      if (b.environment.hitTest != nullptr)
      {
        FUN_002148a8_swept_hit_test(*burst, static_cast<std::size_t>(entry),
                                    b.work.attacks.record[1], *b.environment.hitTest);
      }
      if ((burst->flags06 & 1u) != 0)
      {
        b.destroy(entry);
      }
    }

    // FUN_002B5E00.
    void FUN_002b5e00_step_shots(Boss &b)
    {
      for (Shot &charge : b.work.charges)
      {
        FUN_002b5730_step_charge(b, charge);
      }
      for (Shot &beam : b.work.beams)
      {
        FUN_002b59d8_step_beam(b, beam);
      }
      for (std::int32_t &impact : b.work.impacts)
      {
        FUN_002b5d40_step_impact(b, impact);
      }
    }

    // FUN_002B5310: three frames between shots. The first is off the egg's own
    // arms, the rest off its spine, one bone further down each time.
    void FUN_002b5310_fire_volley(Boss &b)
    {
      OriginalEntity &entity = b.entity;
      const OriginalEntity *chest = b.at(b.work.bodies[4]);
      if (chest == nullptr || entity.quarisVolley1c4 == 0 ||
          (b.player.collisionFlags0c & 0x1000u) == 0 || (chest->collisionFlags0c & 0x1000u) == 0 ||
          !expired(entity.quarisShotTimer1b2, b.ticks()))
      {
        return;
      }
      const bool atPlayer = entity.quarisAtPlayer1c8 != 0;
      const auto spine = static_cast<std::uint8_t>(entity.quarisShots1c6 + 7);
      const bool first = entity.quarisShots1c6 == 0;
      const Vec3 aim = FUN_002b5078_aim(b, atPlayer);
      switch (entity.quarisKind1c5)
      {
      case 0:
      case 1:
      {
        const bool left = entity.quarisKind1c5 == 0;
        if (first)
        {
          const std::uint8_t arm = left ? 0x23 : 0x25;
          FUN_002b55b0_spawn_charge(b, 0.0f, arm, aim, atPlayer);
          FUN_002b55b0_spawn_charge(b, 0.0f, static_cast<std::uint8_t>(arm + 1), aim, atPlayer);
        }
        else
        {
          FUN_002b55b0_spawn_charge(b, left ? 0.03f : -0.03f, spine, aim, atPlayer);
        }
        break;
      }
      case 9:
        if (first)
        {
          for (std::uint8_t arm = 0x23; arm <= 0x26; ++arm)
          {
            FUN_002b55b0_spawn_charge(b, 0.0f, arm, aim, atPlayer);
          }
        }
        else
        {
          FUN_002b55b0_spawn_charge(b, 0.03f, spine, aim, atPlayer);
          const Vec3 again = FUN_002b5078_aim(b, atPlayer);
          FUN_002b55b0_spawn_charge(b, -0.03f, spine, again, atPlayer);
        }
        break;
      default:
        break;
      }
      entity.quarisShotTimer1b2 = 0x60;
      ++entity.quarisShots1c6;
      if (entity.quarisShotLimit1c7 < entity.quarisShots1c6)
      {
        entity.quarisVolley1c4 = 0;
      }
    }

    // -------------------------------------------------------------- the player

    // FUN_00245978: where he stands now is where he comes back to.
    void FUN_00245978_record_home(Boss &b)
    {
      const auto tenths = [](float value)
      {
        return static_cast<std::uint32_t>(static_cast<std::uint16_t>(
            static_cast<std::int16_t>(static_cast<std::int32_t>(value * 10.0f))));
      };
      const std::uint32_t x = tenths(b.player.positionX20);
      const std::uint32_t y = tenths(b.player.positionZ24);
      const std::uint32_t z = tenths(b.player.positionY28);
      b.writeControl(control::kPosX26, 2, x);
      b.writeControl(control::kPosX14, 2, x);
      b.writeControl(control::kPosY28, 2, y);
      b.writeControl(control::kPosY16, 2, y);
      b.writeControl(control::kPosZ2a, 2, z);
      b.writeControl(control::kPosZ18, 2, z);
    }

    // FUN_002B3768. -1 once he has used them up.
    std::int16_t FUN_002b3768_next_platform(Boss &b)
    {
      if (0 <= b.work.platform1900)
      {
        b.work.standing1908[static_cast<std::size_t>(b.work.platform1900)] = false;
      }
      ++b.work.jumpIndex16f9;
      const auto index = static_cast<std::size_t>(b.work.jumpIndex16f9);
      return index < kDAT_0034f120_jumpOrder.size() ? kDAT_0034f120_jumpOrder[index]
                                                    : std::int16_t{-1};
    }

    void startJump(Boss &b)
    {
      OriginalEntity &player = b.player;
      b.work.platform1900 = FUN_002b3768_next_platform(b);
      Vec3 to{};
      if (0 <= b.work.platform1900)
      {
        to = DAT_00326098_platforms()[static_cast<std::size_t>(b.work.platform1900)];
      }
      const Vec3 from{player.positionX20, player.positionZ24, player.positionY28};
      player.facingRadians5c = std::atan2(to.y - from.y, to.x - from.x);
      const std::array<Vec3, 3> points{
          {from, {from.x, from.y, to.z < from.z ? from.z + 4.0f : to.z + 3.0f}, to}};
      b.work.jump16fc.FUN_00266a78_build(points, false);
      DAT_003555d1_suspendPushOut() = true;
      player.halfword04 = static_cast<std::uint16_t>(player.halfword04 | 0x119u);
      player.fadeRamp62 = 0;
      FUN_00225bc8_set_animation(player, 0x0C);
      b.parkPlayer();
      ++b.work.jumpStep16f6;
    }

    // FUN_00227070 under him; 128 over a hole.
    float groundBelow(Boss &b)
    {
      const OriginalEntity &player = b.player;
      if (b.environment.terrainSurface)
      {
        const auto surface = b.environment.terrainSurface(
            player.positionX20, player.positionZ24, player.positionY28, player.height58,
            player.radius54, player.halfword04, player.rejectTerrainMask74);
        if (surface.has_value())
        {
          return surface->height;
        }
      }
      return 128.0f;
    }

    void stepJump(Boss &b)
    {
      OriginalEntity &player = b.player;
      if (b.work.jumpStep16f6 == 0)
      {
        startJump(b);
      }
      if (b.work.jumpStep16f6 != 1)
      {
        return;
      }
      player.fadeRamp62 = static_cast<std::uint16_t>(player.fadeRamp62 + b.ticks());
      const auto elapsed = static_cast<std::int16_t>(player.fadeRamp62);
      if (0x12C0 < elapsed)
      {
        player.halfword04 = static_cast<std::uint16_t>(player.halfword04 & 0xFEEEu);
        DAT_003555d1_suspendPushOut() = false;
        player.groundHeight4c = groundBelow(b);
        b.work.playerPhase16f5 = b.work.platform1900 < 0 ? kLastPlatformGone : kLanded;
        return;
      }
      const float through = static_cast<float>(elapsed) / 4800.0f;
      const std::uint16_t clip = through < 0.5f ? 0x0C : 0x0D;
      if (player.animationA0 != clip)
      {
        FUN_00225bc8_set_animation(player, clip);
      }
      b.camera(6, through < 0.4000000059604645f ? 1 : through < 0.699999988079071f ? 2 : 3, 4);
      const Vec3 at = b.work.jump16fc.FUN_00266ce8_sample(through);
      player.positionX20 = at.x;
      player.positionZ24 = at.y;
      player.positionY28 = at.z;
      player.groundPrimitive0a = -1;
    }

    // FUN_002B1568.
    void FUN_002b1568_step_player(Boss &b)
    {
      if (b.entity.state60 == 0 || !b.work.allocated)
      {
        return;
      }
      OriginalEntity &player = b.player;
      if (b.work.playerPhase16f5 != kStanding)
      {
        player.flags06 = static_cast<std::uint16_t>(player.flags06 & 0xFFEFu);
        player.freezeTimerBd = 0;
        player.hitFlagsC2 = 0;
        player.pendingDamageBe = 0;
      }
      switch (b.work.playerPhase16f5)
      {
      case kJumping:
        stepJump(b);
        return;
      case kLanded:
        b.releaseCamera();
        player.halfword04 = static_cast<std::uint16_t>(player.halfword04 & 0xFFF7u);
        FUN_00225bc8_set_animation(player, 2);
        b.freePlayer();
        FUN_00245978_record_home(b);
        b.work.playerPhase16f5 = kStanding;
        return;
      case kLastPlatformGone:
        b.releaseCamera();
        player.halfword04 = static_cast<std::uint16_t>(player.halfword04 & 0xFFEFu);
        b.parkPlayer();
        b.work.playerPhase16f5 = kHanging;
        return;
      case kHanging:
        if (player.animationA0 != 0x0C)
        {
          FUN_00225bc8_set_animation(player, 0x0C);
        }
        player.halfword04 = static_cast<std::uint16_t>(player.halfword04 | 8u);
        return;
      case kTouched:
        b.work.playerPhase16f5 = kFalling;
        return;
      case kFalling:
        b.work.playerPhase16f5 = kStanding;
        player.halfword04 = static_cast<std::uint16_t>(player.halfword04 & 0xFFF7u);
        player.groundHeight4c -= 10.0f;
        player.maxStepDown7c = 10.0f;
        player.pendingDamageBe = 999;
        return;
      default:
        return;
      }
    }

    // --------------------------------------------------------------- the states

    // FUN_002AEF70. With no platform left it only dives.
    void FUN_002aef70_pick_state(Boss &b)
    {
      OriginalEntity &entity = b.entity;
      std::uint16_t next = kDAT_00326178_sequence[entity.quarisMove1ac];
      if (b.work.platform1900 < 0)
      {
        next = entity.animationA0 == 2 ? 4 : 5;
      }
      if (static_cast<std::int16_t>(b.player.staggerTimer12a) < 1)
      {
        FUN_002b1b68_unmark_all(b);
        next = 3;
      }
      entity.state60 = next;
      entity.quarisStarted1bf = 0;
      ++entity.quarisMove1ac;
      if (0x0C < entity.quarisMove1ac)
      {
        entity.quarisMove1ac = 0;
      }
    }

    // FUN_002AF190.
    void state0_init(Boss &b)
    {
      OriginalEntity &entity = b.entity;
      entity.scale14c = 2.5f;
      entity.scaleZ150 = 2.5f;
      applyStats(entity, b.environment);
      entity.halfword08 = static_cast<std::uint16_t>(entity.halfword08 | 0x80u);
      entity.halfword04 = static_cast<std::uint16_t>(entity.halfword04 | 0x11u);
      FUN_00225bf0_set_state_and_animation(entity, 3, 0);
      if (b.environment.FUN_0023f8b8_bind_battle_actor)
      {
        entity.battleActorRecord198 = b.environment.FUN_0023f8b8_bind_battle_actor(b.slot);
      }
      if (b.environment.DAT_00355de0_quarisAura != nullptr)
      {
        b.environment.DAT_00355de0_quarisAura->FUN_002b3c50_fill(b.environment.random);
      }

      b.work = Work{};
      b.work.allocated = true;
      b.work.platforms.fill(-1);
      b.work.debris.fill(-1);
      b.work.targets.fill(-1);
      b.work.fragments.fill(-1);
      b.work.impacts.fill(-1);
      b.work.bodies.fill(-1);
      b.work.limbs.fill(-1);
      FUN_00216078_fill_attack_records(static_cast<std::int16_t>(entity.typeId00), b.work.attacks,
                                       b.environment);
      globals().DAT_00355444_shieldTimer = kShieldTicks;
      globals().DAT_00355440_shieldUp = false;

      // 0x0034F110 is the identity: prop 0x272 + n stands in for platform n
      // when it breaks, and stays hidden until then.
      for (std::size_t index = 0; index < kPlatformCount; ++index)
      {
        const std::size_t made =
            allocate(kPropBase + static_cast<std::int32_t>(index), b.environment);
        if (made >= kEntitySlotCount)
        {
          continue;
        }
        b.work.platforms[index] = static_cast<std::int32_t>(made);
        OriginalEntity &platform = b.pool.slot(made);
        const Vec3 &at = DAT_00326098_platforms()[index];
        platform.facingRadians5c = kThreeQuarterTurn;
        platform.positionX20 = at.x;
        platform.positionZ24 = at.y;
        platform.positionY28 = at.z;
        platform.groundHeight4c = at.z;
        platform.halfword04 = static_cast<std::uint16_t>(platform.halfword04 | 0x11u);
        platform.halfword08 = static_cast<std::uint16_t>(platform.halfword08 | 1u);
        b.showPlatform(index, true);
        b.setPlatformGround(index, true);
        b.work.standing1908[index] = true;
      }

      for (std::int32_t &entry : b.work.bodies)
      {
        const std::size_t made = allocate(kHitBodySpawnType, b.environment);
        if (made >= kEntitySlotCount)
        {
          continue;
        }
        entry = static_cast<std::int32_t>(made);
        OriginalEntity &body = b.pool.slot(made);
        body.battleFlags96 = static_cast<std::uint8_t>(body.battleFlags96 | 0x21u);
        body.halfword04 = static_cast<std::uint16_t>((body.halfword04 & 0xFFEFu) | 0x100u);
        body.descriptorFlags02 = static_cast<std::uint16_t>(body.descriptorFlags02 | 8u);
        body.animationA0 = 0;
        body.maxHitPoints128 = 1;
        body.staggerTimer12a = 1;
        // Only +0x00 changes; the model stays the one it was allocated with.
        body.modelTypeId15c = static_cast<std::int16_t>(kHitBodySpawnType);
        body.typeId00 = kHitBodyType;
        body.scale14c = 0.0010000000474974513f;
        body.scaleZ150 = 0.0010000000474974513f;
        body.defence12e = entity.defence12e;
        body.radius54 = 0.25f;
        body.hitVolumeRadius11c = 0.25f;
        body.height58 = 0.5f;
        body.hitVolumeHeight120 = 0.5f;
        body.groundHeight4c = kNoFloor;
        body.previousGroundHeight50 = kNoFloor;
      }
      b.releaseCamera();
    }

    // FUN_002AF5E0. It never clears +0x1BF, so state 2 after it runs without
    // setting itself up: still at this state's speed, and from angle zero.
    void state1_rise(Boss &b)
    {
      OriginalEntity &entity = b.entity;
      if (entity.quarisStarted1bf == 0)
      {
        entity.positionX20 = 1.8569999933242798f;
        entity.positionZ24 = -3.8350000381469727f;
        entity.positionY28 = -5.0f;
        entity.groundHeight4c = -5.0f;
        entity.quarisSpeed1a0 = 20.0f;
        b.work.timer1904 = FUN_002b3b40_travel(entity.positionY28, kShaftTop, 20.0f);
        FUN_00225bc8_set_animation(entity, 5);
        b.setScriptWork(1, 0);
        entity.quarisStarted1bf = 1;
      }
      if (entity.animationA0 != 5)
      {
        return;
      }
      if (stateExpired(b))
      {
        FUN_00225bf0_set_state_and_animation(entity, 2, 10);
        b.setScriptWork(1, 1);
        return;
      }
      entity.desiredDeltaY38 += b.perFrame(entity.quarisSpeed1a0);
    }

    // One frame round the shaft. `way` is +1 or -1.
    void circle(Boss &b, float way)
    {
      OriginalEntity &entity = b.entity;
      entity.facingRadians5c = entity.quarisAngle1a8 + way * kQuarterTurn;
      entity.quarisAngle1a8 += way * b.perFrame(entity.quarisSpeed1a0);
      entity.positionX20 = std::cos(entity.quarisAngle1a8) * kOrbitRadius;
      entity.positionZ24 = std::sin(entity.quarisAngle1a8) * kOrbitRadius;
    }

    void startCircle(Boss &b)
    {
      b.entity.quarisAngle1a8 = FUN_002b22c0_bearing(b.entity);
      b.entity.quarisSpeed1a0 = 10.0f;
    }

    // FUN_002AF6E8 and FUN_002AF7D8.
    void state2_3_hover(Boss &b, bool circling)
    {
      OriginalEntity &entity = b.entity;
      if (circling)
      {
        b.camera(9, 1, 1);
      }
      if (entity.quarisStarted1bf == 0)
      {
        startCircle(b);
        entity.positionY28 = b.player.positionY28 + 1.0f;
        FUN_00225bc8_set_animation(entity, 2);
        entity.quarisStarted1bf = 1;
      }
      if (circling)
      {
        circle(b, -1.0f);
      }
      else
      {
        entity.facingRadians5c = entity.quarisAngle1a8 - kQuarterTurn;
      }
    }

    void easePitch(Boss &b)
    {
      b.entity.rotationX154 += FUN_0023a320_approach_angle(
          b.entity.rotationX154, b.entity.quarisPitch1c0,
          static_cast<float>(b.ticks()) * kPitchRate * 0.03125f);
    }

    // The way out of both kinds of pass: back on the circle, six units past
    // him, and round the other way until it is level.
    void leavePass(Boss &b, float from, std::uint16_t clip, float pitch)
    {
      OriginalEntity &entity = b.entity;
      startCircle(b);
      entity.positionY28 = from;
      entity.quarisLift1a4 = 20.0f;
      b.work.timer1904 = FUN_002b3b40_travel(from, b.player.positionY28 + 1.0f, 20.0f);
      FUN_00225bc8_set_animation(entity, clip);
      entity.quarisPitch1c0 = pitch;
      entity.halfword08 = static_cast<std::uint16_t>(entity.halfword08 | 0x10u);
    }

    // FUN_002AF860 and FUN_002AFC08: one circle out of sight, straight through
    // where he stands, and one circle back.
    void state4_5_dive(Boss &b, bool fromBelow)
    {
      OriginalEntity &entity = b.entity;
      const std::uint16_t outClip = fromBelow ? 1 : 2;
      const std::uint16_t passClip = fromBelow ? 5 : 3;
      const std::uint16_t backClip = fromBelow ? 2 : 1;
      const auto outCamera = static_cast<std::int16_t>(outClip);
      const float away = fromBelow ? b.player.positionY28 + 6.0f : b.player.positionY28 - 6.0f;
      const float lift = fromBelow ? -1.0f : 1.0f;
      const float pitch = fromBelow ? kFifteenDegrees : -kFifteenDegrees;
      if (entity.quarisStarted1bf == 0)
      {
        startCircle(b);
        entity.quarisLift1a4 = 20.0f;
        b.work.timer1904 =
            FUN_002b3b40_travel(entity.positionY28, away, fromBelow ? 20.0f : 10.0f);
        FUN_00225bc8_set_animation(entity, outClip);
        entity.quarisStarted1bf = 1;
        entity.quarisPitch1c0 = pitch;
        if (fromBelow)
        {
          entity.halfword08 = static_cast<std::uint16_t>(entity.halfword08 | 0x10u);
        }
      }
      easePitch(b);
      if (entity.animationA0 == outClip)
      {
        b.camera(10, outCamera, 0);
        if (stateExpired(b))
        {
          const float start = fromBelow ? kShaftBottom : kShaftTop;
          entity.positionX20 = b.player.positionX20;
          entity.positionZ24 = b.player.positionZ24;
          entity.positionY28 = start;
          entity.quarisLift1a4 = 60.0f;
          b.work.timer1904 = FUN_002b3b40_travel(kShaftTop, kShaftBottom, 60.0f);
          FUN_00225bc8_set_animation(entity, passClip);
          entity.quarisPitch1c0 = 0.0f;
          return;
        }
        circle(b, fromBelow ? 1.0f : -1.0f);
      }
      else if (entity.animationA0 == passClip)
      {
        b.camera(10, outCamera, 0);
        if (stateExpired(b))
        {
          leavePass(b, away, backClip, pitch);
          return;
        }
        FUN_002b2128_hit_platform(b);
        entity.desiredDeltaY38 -= lift * b.perFrame(entity.quarisLift1a4);
        return;
      }
      else if (entity.animationA0 == backClip)
      {
        b.camera(10, static_cast<std::int16_t>(backClip), 0);
        if (stateExpired(b))
        {
          entity.quarisPitch1c0 = 0.0f;
          FUN_002aef70_pick_state(b);
          return;
        }
        circle(b, fromBelow ? -1.0f : 1.0f);
      }
      else
      {
        return;
      }
      entity.desiredDeltaY38 += lift * b.perFrame(entity.quarisLift1a4);
    }

    // FUN_002AFFC8 and FUN_002B0AA8.
    void state7_10_circle_and_shoot(Boss &b, bool clockwise)
    {
      OriginalEntity &entity = b.entity;
      const std::uint16_t clip = clockwise ? 2 : 1;
      if (entity.quarisStarted1bf == 0)
      {
        b.work.timer1904 = 32000;
        startCircle(b);
        entity.positionY28 = b.player.positionY28 + 1.0f;
        FUN_00225bc8_set_animation(entity, clip);
        entity.quarisStarted1bf = 1;
        b.releaseCamera();
        entity.quarisVolleyTimer1ae = entity.quarisReload1b0;
      }
      b.camera(10, static_cast<std::int16_t>(clip), 0);
      easePitch(b);
      if (stateExpired(b))
      {
        FUN_002aef70_pick_state(b);
        return;
      }
      if (expired(entity.quarisVolleyTimer1ae, b.ticks()))
      {
        FUN_002b5190_arm_volley(b, clockwise ? 1 : 0);
        entity.quarisVolleyTimer1ae = entity.quarisReload1b0;
      }
      circle(b, clockwise ? -1.0f : 1.0f);
      if (expired(b.work.hum1914, b.ticks()))
      {
        b.cue(0x156);
        b.work.hum1914 = static_cast<std::uint16_t>((roll(b.environment) % 300u + 300u) * 0x20u);
      }
    }

    void playSlot2(Boss &b)
    {
      if (b.environment.FUN_00205d90_play_music_slot)
      {
        b.environment.FUN_00205d90_play_music_slot(2, 1000);
      }
    }

    // FUN_002B01E8 and FUN_002B0648: up or down one of five columns, shooting.
    void state8_9_pass_and_shoot(Boss &b, bool rising)
    {
      OriginalEntity &entity = b.entity;
      const std::uint16_t outClip = rising ? 2 : 1;
      const std::uint16_t passClip = rising ? 0x0B : 0x0C;
      const std::uint16_t backClip = rising ? 1 : 2;
      const float away = rising ? b.player.positionY28 + 6.0f : b.player.positionY28 - 6.0f;
      const float lift = rising ? -1.0f : 1.0f;
      const float pitch = rising ? kFifteenDegrees : -kFifteenDegrees;
      if (entity.quarisStarted1bf == 0)
      {
        startCircle(b);
        entity.quarisLift1a4 = 20.0f;
        b.work.timer1904 = FUN_002b3b40_travel(entity.positionY28, away, 20.0f);
        FUN_00225bc8_set_animation(entity, outClip);
        entity.quarisStarted1bf = 1;
        entity.quarisPitch1c0 = pitch;
        b.releaseCamera();
        b.cue(rising ? 0x158 : 0x157);
      }
      b.camera(10, static_cast<std::int16_t>(outClip), 0);
      easePitch(b);
      if (entity.animationA0 == outClip)
      {
        if (stateExpired(b))
        {
          entity.quarisSpeed1a0 = 50.0f;
          entity.quarisLift1a4 = 60.0f;
          const auto &column = kDAT_00326110_columns[roll(b.environment) % 5u];
          entity.positionX20 = column[0];
          entity.positionZ24 = column[1];
          entity.positionY28 = rising ? kShaftBottom : kShaftTop;
          b.work.timer1904 =
              FUN_002b3b40_travel(kShaftBottom, kShaftTop, entity.quarisLift1a4);
          FUN_00225bc8_set_animation(entity, passClip);
          entity.quarisPitch1c0 = 0.0f;
          entity.quarisVolleyTimer1ae = entity.quarisReload1b0;
          entity.facingRadians5c = FUN_0023a4b8_bearing(entity, b.player);
          playSlot2(b);
          return;
        }
        circle(b, rising ? -1.0f : 1.0f);
      }
      else if (entity.animationA0 == passClip)
      {
        if (stateExpired(b))
        {
          leavePass(b, away, backClip, pitch);
          if (b.environment.FUN_00206260_ramp_down_music_slot)
          {
            b.environment.FUN_00206260_ramp_down_music_slot(2, 500, 0);
          }
          return;
        }
        entity.desiredDeltaY38 -= lift * b.perFrame(entity.quarisSpeed1a0);
        if (expired(entity.quarisVolleyTimer1ae, b.ticks()))
        {
          FUN_002b5190_arm_volley(b, 9);
          entity.quarisVolleyTimer1ae = entity.quarisReload1b0;
        }
        return;
      }
      else if (entity.animationA0 == backClip)
      {
        b.camera(10, static_cast<std::int16_t>(backClip), 0);
        if (stateExpired(b))
        {
          entity.quarisPitch1c0 = 0.0f;
          FUN_002aef70_pick_state(b);
          return;
        }
        circle(b, rising ? 1.0f : -1.0f);
      }
      else
      {
        return;
      }
      entity.desiredDeltaY38 += lift * b.perFrame(entity.quarisLift1a4);
    }

    // FUN_002B0CC8.
    void state11_death(Boss &b)
    {
      OriginalEntity &entity = b.entity;
      OriginalEntity &player = b.player;
      Work &work = b.work;
      if (entity.quarisStarted1bf == 0)
      {
        // It walks the beams twice and the bursts not at all, so a burst that
        // is already out finishes and can still hurt.
        for (Shot &charge : work.charges)
        {
          b.destroy(charge.slot);
        }
        for (Shot &beam : work.beams)
        {
          b.destroy(beam.slot);
        }
        FUN_002b1b68_unmark_all(b);
        entity.quarisSpeed1a0 = 5.0f;
        FUN_00225bc8_set_animation(entity, 0x0E);
        entity.positionX20 = 1.0f;
        entity.positionZ24 = 2.0f;
        entity.positionY28 = 5.0f;
        const Vec3 &last = DAT_00326098_platforms()[6];
        player.positionX20 = last.x;
        player.positionZ24 = last.y;
        player.groundHeight4c = last.z;
        player.positionY28 = last.z;
        player.facingRadians5c = FUN_0023a4b8_bearing(player, entity);
        player.halfword04 = static_cast<std::uint16_t>(player.halfword04 | 0x100u);
        FUN_00245978_record_home(b);
        entity.quarisDeath1b8 = 0;
        entity.quarisStarted1bf = 1;
        b.releaseCamera();
        b.cue(0x159);
      }

      if (entity.quarisDeath1b8 <= 3)
      {
        b.camera(12, 1, 9);
      }
      switch (entity.quarisDeath1b8)
      {
      case 0:
        if ((entity.flags06 & 1u) != 0)
        {
          for (std::size_t index = 0; index < kBodyCount; index += 4)
          {
            const std::size_t made = allocate(kDeathLimbType, b.environment);
            if (made >= kEntitySlotCount)
            {
              continue;
            }
            OriginalEntity &limb = b.pool.slot(made);
            limb.attachBone194 = static_cast<std::int8_t>(kDAT_00326150_bodyBones[index]);
            limb.positionX20 = 0.0f;
            limb.positionZ24 = 0.0f;
            limb.positionY28 = 0.0f;
            limb.halfword04 = 0x119;
            limb.scale14c = 0.30000001192092896f;
            limb.scaleZ150 = 0.30000001192092896f;
            limb.parentSlot192 = static_cast<std::int16_t>(b.slot);
            work.limbs[index] = static_cast<std::int32_t>(made);
            // FUN_0023A620(limb, 0, 9).
            limb.stateResetA4 = 0;
            limb.animationA0 = 0;
            limb.timelineCursorA8 = static_cast<std::uint16_t>((roll(b.environment) % 9u) * 2u);
          }
          entity.quarisDeath1b8 = 1;
          entity.fadeRamp62 = 0x1680;
          entity.flags06 = static_cast<std::uint16_t>(entity.flags06 | 0x10u);
          b.cue(0x15E);
        }
        break;
      case 1:
        if (expired(entity.fadeRamp62, b.ticks()))
        {
          entity.fadeRamp62 = 0x1680;
          entity.quarisDeath1b8 = 2;
        }
        break;
      case 2:
        if (expired(entity.fadeRamp62, b.ticks()))
        {
          FUN_0023abb0_arm_white_out(0xFFFFFF);
          entity.quarisDeath1b8 = 3;
        }
        break;
      case 3:
        if (FUN_0023abd0_step_white_out(b.environment))
        {
          for (std::int32_t &limb : work.limbs)
          {
            b.destroy(limb);
          }
          b.releaseCamera();
          entity.quarisDeath1b8 = 99;
          entity.fadeRamp62 = 0x1680;
          b.cue(0x159);
        }
        break;
      default:
        break;
      }

      if (entity.quarisDeath1b8 == 99)
      {
        b.camera(11, 1, 10);
        const float left = static_cast<float>(static_cast<std::int16_t>(entity.fadeRamp62)) / 5760.0f;
        entity.fadeLevel134 =
            static_cast<std::uint8_t>(static_cast<std::int32_t>(left * 124.0f) + 3);
        if ((entity.flags06 & 0x11u) == 1u)
        {
          entity.flags06 = static_cast<std::uint16_t>(entity.flags06 | 0x10u);
        }
        if (expired(entity.fadeRamp62, b.ticks()))
        {
          b.releaseCamera();
          entity.halfword08 = static_cast<std::uint16_t>(entity.halfword08 | 1u);
          b.setScriptWork(0, 3000);
          FUN_002b4f68_release_lights(b);
          return;
        }
        entity.positionY28 -= b.perFrame(entity.quarisSpeed1a0);
      }
      // Its limbs' crackle, restarted each time the first one's clip ends.
      const OriginalEntity *limb = b.at(work.limbs[0]);
      if (limb != nullptr && (limb->flags06 & 1u) != 0)
      {
        b.cue(0x15E);
      }
    }

    // -------------------------------------------------------------- the wrapper

    // FUN_002AF010, the four actions the script sends of the five it knows.
    void FUN_002af010_act(Boss &b, const Record &record, std::uint8_t action)
    {
      OriginalEntity &entity = b.entity;
      switch (action)
      {
      case 1:
        entity.quarisStarted1bf = 0;
        FUN_00225bf0_set_state_and_animation(entity, 0, 10);
        record.setCurrent(1);
        break;
      case 6:
        entity.quarisStarted1bf = 0;
        FUN_00225bf0_set_state_and_animation(entity, 3, 10);
        record.setCurrent(6);
        break;
      case 0x0C:
        entity.quarisStarted1bf = 0;
        FUN_00225bf0_set_state_and_animation(entity, 1, 10);
        break;
      case 0x0D:
        FUN_002b37e8_settle_platforms(b);
        break;
      case 0x0E:
        FUN_002b4e18_claim_lights(b);
        {
          const std::int8_t index = b.claimLight();
          if (auto *light = b.light(index))
          {
            entity.lightSlot195 = index;
            light->radius = 3.0f;
          }
        }
        ++entity.spawnParam94;
        globals().DAT_00355440_shieldUp = true;
        b.player.halfword04 = 0x80;
        FUN_002aef70_pick_state(b);
        b.releaseCamera();
        break;
      default:
        break;
      }
    }

    // FUN_002AEEC8. True for action 10, which skips the damage and the freeze
    // for as long as it is pending.
    bool FUN_002aeec8_action_check(Boss &b)
    {
      const Record record{b.environment, b.entity.battleActorRecord198};
      const std::uint8_t action = record.valid() ? record.read().pendingAction0e : std::uint8_t{0};
      if (action == 0)
      {
        return false;
      }
      if (action == 10 || action == 11)
      {
        record.setCurrent(action);
        return action == 10;
      }
      FUN_002af010_act(b, record, action);
      record.setPending(0);
      return false;
    }

    // FUN_002AEBE0:14-63, everything it runs while the fight is on.
    void serviceFight(Boss &b)
    {
      if (b.environment.DAT_00343878_frameFeedback != nullptr)
      {
        b.environment.DAT_00343878_frameFeedback->FUN_00264470_set_alpha_and_transform(0x3C, 0, 0,
                                                                                       0, 0, 0);
      }
      if (b.work.playerPhase16f5 == kStanding)
      {
        if ((b.player.collisionFlags0c & 0x1000u) == 0)
        {
          b.parkPlayer();
        }
        else if (b.readControl(control::kPendingAction0e, 1) == 0x0B)
        {
          b.freePlayer();
        }
      }
      FUN_002b21c0_touch_player(b);
      FUN_002b1e90_watch_pass(b);
      FUN_002b2a88_step_pieces(b);
      FUN_002b3930_bob_platforms(b);
      FUN_002b2f48_spawn_target(b);
      FUN_002b5e00_step_shots(b);
      FUN_002b4a90_step_shield(b);
      FUN_002b4b10_step_lights(b);
      FUN_002b5310_fire_volley(b);
    }

    // FUN_002AEBE0:88-121.
    void takeDamage(Boss &b)
    {
      OriginalEntity &entity = b.entity;
      Globals &shared = globals();
      if (shared.DAT_00355440_shieldUp)
      {
        shared.DAT_00355440_shieldUp = false;
        shared.DAT_00355444_shieldTimer = kShieldTicks;
      }
      else
      {
        const auto damage = static_cast<std::int16_t>(entity.pendingDamageBe);
        const auto before = static_cast<std::int16_t>(entity.staggerTimer12a);
        if (b.environment.FUN_002d5630_damage_bar)
        {
          b.environment.FUN_002d5630_damage_bar(
              true, before, static_cast<std::int16_t>(entity.maxHitPoints128), damage);
        }
        entity.staggerTimer12a = static_cast<std::uint16_t>(before - damage);
        if (0 < static_cast<std::int16_t>(entity.staggerTimer12a))
        {
          b.cue(0x15A);
          entity.quarisFlash1bc = 0xA00;
          shared.DAT_00355444_shieldTimer -= 0xC80;
        }
        else
        {
          // FUN_00246290: the player's half of the battle is over.
          b.writeControl(control::kFlags38, 4, b.readControl(control::kFlags38, 4) | 4u);
          entity.quarisVolley1c4 = 0;
          entity.quarisStarted1bf = 0;
          entity.halfword04 = static_cast<std::uint16_t>(entity.halfword04 | 0x10u);
          b.player.halfword04 = static_cast<std::uint16_t>(b.player.halfword04 | 0x10u);
          FUN_00225bf0_set_state_and_animation(entity, 0x0B, 10);
        }
      }
      entity.hitFlagsC2 = 0;
      entity.pendingDamageBe = 0;
    }

    // FUN_002B1530.
    void FUN_002b1530_step_flash(Boss &b)
    {
      if (b.entity.quarisFlash1bc == 0)
      {
        b.entity.fadeColor138 = 0;
        return;
      }
      b.entity.quarisFlash1bc = countdown(b.entity.quarisFlash1bc, b.environment);
      b.entity.fadeColor138 = kFlashTint;
    }
  } // namespace

  void FUN_002aebe0_quaris_boss(OriginalEntity &entity,
                                std::size_t slot,
                                const ActorEnvironment &environment,
                                ActorTrace &trace)
  {
    if (environment.entityPool == nullptr || environment.dispatchTable == nullptr)
    {
      return;
    }
    EntityPool &pool = *environment.entityPool;
    Boss b{entity, slot, environment, pool, DAT_0035543c_work(), pool.slot(0)};
    if (static_cast<std::int16_t>(b.player.staggerTimer12a) < 1)
    {
      return;
    }
    FUN_002b1530_step_flash(b);
    FUN_002b1400_carry_bodies(b);
    if (entity.spawnParam94 != 0)
    {
      serviceFight(b);
    }
    if (environment.DAT_00355060_scriptWork &&
        2999 < static_cast<std::int32_t>(environment.DAT_00355060_scriptWork(0)))
    {
      return;
    }
    FUN_002b1568_step_player(b);
    if (entity.spawnParam94 != 0)
    {
      if (0 <= b.work.platform1900)
      {
        b.player.collisionFlags0c &= ~1u;
      }
      FUN_002b1308_collect_hits(b);
    }

    if (!FUN_002aeec8_action_check(b))
    {
      if (entity.freezeTimerBd != 0)
      {
        entity.freezeTimerBd = static_cast<std::int8_t>(entity.freezeTimerBd - 1);
        if (entity.freezeTimerBd != 0)
        {
          return;
        }
      }
      if (entity.pendingDamageBe != 0)
      {
        takeDamage(b);
      }
    }

    trace.recordStateDispatch(entity.typeId00, entity.state60,
                              environment.dispatchTable->stateHandler(kPTR_FUN_00326198_states,
                                                                      kStateCount, entity.state60),
                              true);
    switch (entity.state60)
    {
    case 0:
      state0_init(b);
      break;
    case 1:
      state1_rise(b);
      break;
    case 2:
    case 3:
      state2_3_hover(b, entity.state60 == 2);
      break;
    case 4:
    case 5:
      state4_5_dive(b, entity.state60 == 5);
      break;
    case 7:
    case 10:
      state7_10_circle_and_shoot(b, entity.state60 == 7);
      break;
    case 8:
    case 9:
      state8_9_pass_and_shoot(b, entity.state60 == 8);
      break;
    case 11:
      state11_death(b);
      break;
    default:
      break;
    }
    entity.groundHeight4c = kNoFloor;
    entity.previousGroundHeight50 = kNoFloor;
  }
} // namespace orphen::ported::entity
