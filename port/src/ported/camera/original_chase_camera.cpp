#include "ported/camera/original_chase_camera.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace orphen::ported::camera
{
  namespace
  {
    using orphen::ported::psm2::Vec3;

    constexpr float kDAT_00352b88_lookAhead = 0.800000011920929f;
    constexpr float kfGpffff833c_probeAhead = 0.10000000149011612f;
    constexpr float kfGpffff8340 = 0.30000001192092896f;
    constexpr float kfGpffff8344 = 0.11999999731779099f;
    constexpr float kfGpffff8348 = 0.029999999329447746f;
    constexpr float kfGpffff834c_replanAt = 0.800000011920929f;
    constexpr int kNavLane = 3;
    constexpr std::size_t kMaxPoints = 16;

    float distanceBetween(const Vec3 &a, const Vec3 &b)
    {
      const float x = a.x - b.x;
      const float y = a.y - b.y;
      const float z = a.z - b.z;
      return std::sqrt(x * x + y * y + z * z);
    }
  } // namespace

  void ChaseCamera::FUN_0025e250_stage(const Vec3 &goal,
                                       float height,
                                       float stopDistance,
                                       float maxStep,
                                       const Vec3 &drawnEye)
  {
    DAT_005721b8_goal_ = goal;
    DAT_00355d0c_height_ = height;
    DAT_00355d10_stopDistance_ = stopDistance;
    DAT_00355d14_maxStep_ = maxStep;
    DAT_00355d00_lastEyeX_ = drawnEye.x;
    DAT_00355d04_lastEyeY_ = drawnEye.y;
    cGpffffad31_flying_ = false; // FUN_00218EA0
  }

  bool ChaseCamera::FUN_0025e420_step(OriginalFieldCamera &camera,
                                      orphen::ported::entity::FollowerNavmesh &navmesh,
                                      const orphen::ported::psm2::Psm2RuntimeState &map,
                                      const orphen::ported::entity::NavProbeFn &probe)
  {
    // It looks where it is going: a point ahead along the last frame's travel.
    const Vec3 eye = camera.DAT_0058c0a8_eye();
    const float heading = std::atan2(eye.y - DAT_00355d04_lastEyeY_, eye.x - DAT_00355d00_lastEyeX_);
    DAT_00355d00_lastEyeX_ = eye.x;
    DAT_00355d04_lastEyeY_ = eye.y;
    const Vec3 lookAt{eye.x + std::cos(heading) * kDAT_00352b88_lookAhead,
                      eye.y + std::sin(heading) * kDAT_00352b88_lookAhead, eye.z};
    return FUN_002189b0_fly(camera, navmesh, map, probe, lookAt) < DAT_00355d10_stopDistance_;
  }

  float ChaseCamera::FUN_002189b0_fly(OriginalFieldCamera &camera,
                                      orphen::ported::entity::FollowerNavmesh &navmesh,
                                      const orphen::ported::psm2::Psm2RuntimeState &map,
                                      const orphen::ported::entity::NavProbeFn &probe,
                                      const Vec3 &lookAt)
  {
    const Vec3 goal{DAT_005721b8_goal_.x, DAT_005721b8_goal_.y,
                    DAT_005721b8_goal_.z + DAT_00355d0c_height_};
    Vec3 eye = camera.DAT_0058c0a8_eye();
    const float toGoal = distanceBetween(eye, goal);

    if (DAT_00355d10_stopDistance_ <= toGoal)
    {
      if (!cGpffffad31_flying_)
      {
        navmesh.FUN_002584b0_flood(map, probe, goal.x, goal.y, goal.z, kNavLane);

        std::vector<Vec3> points{eye};
        const auto *step = navmesh.FUN_00258c70_step(map, probe, nullptr, nullptr, eye.x, eye.y,
                                                     eye.z, kNavLane, false);
        if (step == nullptr)
        {
          // No way there on the graph, so straight at it.
          points.push_back({(eye.x + goal.x) * 0.5f, (eye.y + goal.y) * 0.5f,
                            (eye.z + goal.z) * 0.5f});
          points.push_back(goal);
        }
        while (step != nullptr && step->packedPrimitive != -1)
        {
          const std::int16_t cell = step->packedPrimitive;
          const std::size_t index = static_cast<std::size_t>(cell & 0x3FFF);
          if (index >= map.DAT_003556ac_dRecords80.size())
          {
            break;
          }
          const Vec3 centre = map.DAT_003556ac_dRecords80[index].center;
          points.push_back({centre.x, centre.y, centre.z + DAT_00355d0c_height_});
          if (points.size() >= kMaxPoints)
          {
            break;
          }
          step = navmesh.FUN_00258c70_step(map, probe, nullptr, nullptr, centre.x, centre.y,
                                           centre.z, kNavLane, false);
          if (step != nullptr && step->packedPrimitive == cell)
          {
            break; // the goal's own cell
          }
        }
        if (points.size() < 3)
        {
          return 0.0f; // which reads as arrived
        }

        DAT_0055fee8_curve_.FUN_00266a78_build(points, true);
        cGpffffad31_flying_ = true;
        fGpffffbb20_along_ = 0.0f;
        fGpffffbb24_length_ = 0.0f;
        for (std::size_t i = 1; i < points.size(); ++i)
        {
          fGpffffbb24_length_ += distanceBetween(points[i - 1], points[i]);
        }
      }

      // The step is a share of what is left, capped, and either way divided by
      // how far the next tenth of the curve reaches.
      const float reach = distanceBetween(
          eye, DAT_0055fee8_curve_.FUN_00266ce8_sample(fGpffffbb20_along_ + kfGpffff833c_probeAhead));
      const float left = std::max(toGoal, fGpffffbb24_length_ * (1.0f - fGpffffbb20_along_));
      const float step = std::min(
          ((left - DAT_00355d10_stopDistance_) + kfGpffff8340) * kfGpffff8344 * kfGpffff8348 / reach,
          DAT_00355d14_maxStep_ / reach);
      fGpffffbb20_along_ += step;
      eye = DAT_0055fee8_curve_.FUN_00266ce8_sample(fGpffffbb20_along_);
      if (kfGpffff834c_replanAt <= fGpffffbb20_along_)
      {
        cGpffffad31_flying_ = false;
      }
    }

    camera.FUN_002189b0_write_pose(eye, lookAt);
    return toGoal;
  }

} // namespace orphen::ported::camera
