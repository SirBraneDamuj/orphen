#pragma once

// The camera that flies itself across a room, opcodes 0x4A and 0x4B. s10_e013
// is the only scene that runs it: each time a cage moves, the view travels from
// Orphen to the next one.
//
//   src/FUN_0025e250.c  0x0025E250  opcode 0x4A, which stores where to go
//   src/FUN_0025e420.c  0x0025E420  opcode 0x4B, one frame of the flight
//   src/FUN_002189b0.c  0x002189B0  the flight
//
// The route is the followers' own path graph: lane 3 is flooded from the goal,
// and the cells walked from the eye down to it are the points of a curve.

#include "ported/camera/original_camera_path.h"
#include "ported/camera/original_field_camera.h"
#include "ported/entity/follower_navmesh.h"
#include "ported/psm2/psm2_runtime.h"

namespace orphen::ported::camera
{

  class ChaseCamera
  {
  public:
    // FUN_0025E250's stores. `drawnEye` is DAT_0058BE80/84, the eye the last
    // frame was drawn from.
    void FUN_0025e250_stage(const orphen::ported::psm2::Vec3 &goal,
                            float height,
                            float stopDistance,
                            float maxStep,
                            const orphen::ported::psm2::Vec3 &drawnEye);

    // FUN_0025E420. True once the eye is within the stop distance of the goal.
    bool FUN_0025e420_step(OriginalFieldCamera &camera,
                           orphen::ported::entity::FollowerNavmesh &navmesh,
                           const orphen::ported::psm2::Psm2RuntimeState &map,
                           const orphen::ported::entity::NavProbeFn &probe);

  private:
    float FUN_002189b0_fly(OriginalFieldCamera &camera,
                           orphen::ported::entity::FollowerNavmesh &navmesh,
                           const orphen::ported::psm2::Psm2RuntimeState &map,
                           const orphen::ported::entity::NavProbeFn &probe,
                           const orphen::ported::psm2::Vec3 &lookAt);

    orphen::ported::psm2::Vec3 DAT_005721b8_goal_{};
    float DAT_00355d0c_height_ = 0.0f; // above the goal, and above every cell on the way
    float DAT_00355d10_stopDistance_ = 0.0f;
    float DAT_00355d14_maxStep_ = 0.0f;
    float DAT_00355d00_lastEyeX_ = 0.0f;
    float DAT_00355d04_lastEyeY_ = 0.0f;

    bool cGpffffad31_flying_ = false;
    float fGpffffbb20_along_ = 0.0f;  // 0..1 along the curve
    float fGpffffbb24_length_ = 0.0f; // the curve's chord length
    Curve3 DAT_0055fee8_curve_;
  };

} // namespace orphen::ported::camera
