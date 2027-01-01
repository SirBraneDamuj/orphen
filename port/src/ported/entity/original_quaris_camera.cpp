#include "ported/entity/original_quaris_camera.h"

#include "ported/camera/original_field_camera.h"
#include "ported/entity/battle_enemy_helpers.h"
#include "ported/entity/entity_pool.h"
#include "ported/render/original_frame_feedback.h"

#include <array>
#include <cmath>

namespace orphen::ported::entity
{
  namespace
  {
    using orphen::ported::psm2::Vec3;

    inline constexpr float kPi = 3.141592025756836f;            // 0x353ea8 / eb0
    inline constexpr float kThirtyDegrees = 0.5235986709594727f; // 0x353e68 / e6c / e90
    inline constexpr float kFortyDegrees = 0.6981315612792969f;  // 0x353e88 / e8c / eac / eb4
    inline constexpr float kDAT_00353ea4_orbitLead = 0.785398006439209f;

    // 0x353eb8..ec0, where shot 11 stands.
    inline constexpr Vec3 kShot11Eye{-5.2769999504089355f, -1.159999966621399f, 5.65500020980835f};

    // Shot 12's path: 0x0034F098, 0x00355480 and 0x0034F080.
    inline constexpr std::array<Vec3, 1> kShot12Eye{{{3.023f, -2.926f, 4.682f}}};
    inline constexpr std::array<float, 1> kShot12Roll{{0.0f}};
    inline constexpr std::array<float, 1> kShot12Zoom{{1.0f}};
    inline constexpr std::array<Vec3, 2> kShot12Look{{{0.746f, 0.853f, 11.481f},
                                                     {0.681f, 1.913f, 9.803f}}};

    struct Director
    {
      std::int32_t iGpffffb4f8_installed = 0;
      std::int32_t iGpffffb4fc_shot = 0;
      std::int32_t iGpffffb500_priority = 0;
      std::int32_t iGpffffb504_subShot = 0;
      std::int32_t iGpffffb508_builtFor = 0;
      std::int32_t iGpffffb50c_elapsed = 0;
      Vec3 DAT_0058b6c0_eye{};
    };
    Director &director()
    {
      static Director value{};
      return value;
    }

    Vec3 beside(const OriginalEntity &entity, float bearing, float reach, float height)
    {
      return Vec3{entity.positionX20 + reach * std::cos(bearing),
                  entity.positionZ24 + reach * std::sin(bearing), height};
    }
  } // namespace

  std::int32_t DAT_0035546c_quarisCameraShot()
  {
    return director().iGpffffb4fc_shot;
  }

  void FUN_002adf08_quaris_camera(std::int16_t shot,
                                  std::int16_t subShot,
                                  std::int16_t priority,
                                  const OriginalEntity &boss,
                                  const ActorEnvironment &environment)
  {
    Director &self = director();
    if (shot < 0)
    {
      battle_enemy::roll(environment);
      self.iGpffffb500_priority = -1;
      self.iGpffffb4f8_installed = 0;
      self.iGpffffb508_builtFor = -1;
      self.iGpffffb4fc_shot = -1;
      return;
    }
    if (environment.camera == nullptr || environment.entityPool == nullptr)
    {
      return;
    }
    auto &camera = *environment.camera;
    if (self.iGpffffb4f8_installed == 0)
    {
      camera.FUN_00217e18_release_manual_camera(true);
      camera.FUN_00217d70_set_manual_camera(Vec3{}, Vec3{});
      self.iGpffffb4f8_installed = 1;
      self.iGpffffb504_subShot = 0;
    }
    else if (priority < self.iGpffffb500_priority)
    {
      return;
    }
    if (subShot > 0)
    {
      self.iGpffffb504_subShot = subShot;
    }
    self.iGpffffb4fc_shot = shot;
    self.iGpffffb500_priority = priority;

    auto *smear = environment.DAT_00343878_frameFeedback;
    const auto tilt = [smear](std::int16_t tenths)
    {
      if (smear != nullptr)
      {
        smear->set_DAT_00343880_rotation(tenths);
      }
    };
    const OriginalEntity &player = environment.entityPool->slot(0);
    const Vec3 egg{boss.positionX20, boss.positionZ24, boss.positionY28};
    const std::int32_t sub = self.iGpffffb504_subShot;
    const bool fresh = sub != self.iGpffffb508_builtFor;
    Vec3 &kept = self.DAT_0058b6c0_eye;
    // Uninitialised stack in the original for a sub-shot with no arm. Every
    // call the boss makes has one.
    Vec3 eye = camera.DAT_0058c0a8_eye();
    Vec3 look = camera.DAT_0058be90_lookAt();

    switch (shot)
    {
    case 1:
    {
      const float side = sub == 1 ? -kThirtyDegrees : kThirtyDegrees;
      eye = beside(player, player.facingRadians5c + side, -2.0f,
                   player.positionY28 + (sub == 1 ? -2.0f : 2.0f));
      look = egg;
      break;
    }

    case 5:
      if (fresh)
      {
        // FUN_002B22C0(1, player): from him toward the middle of the arena.
        const float inward = std::atan2(-player.positionZ24, -player.positionX20);
        kept = beside(player, inward, -2.0f, player.positionY28);
        self.iGpffffb508_builtFor = sub;
      }
      if (sub == 1 || sub == 2)
      {
        tilt(0x28);
        eye = Vec3{kept.x, kept.y, kept.z + (sub == 1 ? -2.0f : 2.0f)};
        look = egg;
      }
      else if (sub == 4)
      {
        if (smear != nullptr)
        {
          smear->FUN_00264448_set_alpha(0x50);
        }
        eye = Vec3{kept.x, kept.y, kept.z + 3.0f};
        look = Vec3{player.positionX20, player.positionZ24, player.positionY28 + 1.0f};
      }
      break;

    case 6:
      if (fresh)
      {
        const float heading = player.facingRadians5c;
        if (sub == 1)
        {
          kept = beside(player, heading + kFortyDegrees, 2.0f, kept.z);
        }
        else if (sub == 2)
        {
          kept = beside(player, heading - kFortyDegrees, 1.5f, kept.z);
        }
        else if (sub == 3)
        {
          kept = beside(player, heading + kThirtyDegrees, 3.0f, kept.z);
        }
        self.iGpffffb508_builtFor = sub;
      }
      tilt(0x14);
      if (sub >= 1 && sub <= 3)
      {
        kept.z = player.positionY28 + (sub == 3 ? 2.0f : 1.5f);
      }
      eye = kept;
      look = Vec3{player.positionX20, player.positionZ24, player.positionY28 + 1.0f};
      break;

    case 9:
      eye = beside(boss, std::atan2(boss.positionZ24, boss.positionX20) + kDAT_00353ea4_orbitLead,
                   -8.0f, boss.positionY28);
      look = beside(boss, boss.facingRadians5c, -10.0f, boss.positionY28);
      break;

    case 10:
    {
      const float bearing = battle_enemy::FUN_0023a4b8_bearing(player, boss);
      const float swing = (bearing - kPi) + (sub == 1 ? -kFortyDegrees : kFortyDegrees);
      eye = beside(player, swing, 4.0f, player.positionY28 + 2.5f);
      look = beside(player, bearing, 2.0f, player.positionY28 + 1.0f);
      break;
    }

    case 11:
      tilt(0x14);
      if (fresh)
      {
        kept = kShot11Eye;
        self.iGpffffb508_builtFor = sub;
      }
      eye = kept;
      look = Vec3{0.0f, 1.0f, boss.positionY28 + 2.0f};
      break;

    case 12:
      tilt(0x14);
      if (fresh)
      {
        camera.FUN_00217e18_release_manual_camera(true);
        camera.FUN_00217fe8_set_camera_path(kShot12Eye, kShot12Roll, kShot12Zoom, kShot12Look);
        self.iGpffffb50c_elapsed = 0;
        self.iGpffffb508_builtFor = sub;
      }
      self.iGpffffb50c_elapsed += static_cast<std::int32_t>(environment.frameTicks);
      camera.FUN_00218158_step_camera_path(self.iGpffffb50c_elapsed / 32, 400);
      return;

    default:
      return;
    }

    camera.FUN_00217d10_set_look_at(look);
    camera.FUN_00217d40_set_eye(eye);
  }
} // namespace orphen::ported::entity
