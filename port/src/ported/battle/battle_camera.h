#pragma once

// The two camera movers FUN_0023C340 uses while the target display is up:
// src/FUN_0023db98.c (0x0023DB98) and src/FUN_0023de20.c (0x0023DE20).
//
// `FUN_0023C340` is the whole battle camera and most of it is out of scope
// here -- the encounter's own spline pairs, the per-action framing at
// `DAT_00355C90`/`C94`/`C98`, and the reaction shots. What *is* ported is the
// branch that runs for the 120 frames after a D-pad step, which is the half the
// player actually drives:
//
//   DAT_00354E96 > 0x780   FUN_0023DB98, mode 6:  swing the look direction onto
//                          the target from behind the player's head
//   DAT_00354E96 <= 0x780  FUN_0023DE20, mode 10: sit 2.5 units off the target
//                          and orbit it slowly
//
// Both are called with the *player* as the frame of reference and the target as
// the subject, and both go through the manual-camera path (`cGpffffb6e1` 0x23),
// so the field camera's follow logic is out of the way while they run.
//
// Ghidra's prototypes for both are shifted, because the first two arguments are
// floats in $f12/$f14 and it numbered from $a0. The real ones, read off the
// call sites at 0x0023C808 and 0x0023C848:
//
//   FUN_0023DB98(entity *target, s16 steps, u8 mode, u8 *work, ..., f12, f13, f14)
//   FUN_0023DE20(entity *target, s16 distanceMilli, u8 mode, u8 *work, f12, f13, f14)
//
// and in `FUN_0023DB98` all three float arguments are dead -- the disassembly
// never reads $f12/$f14 before overwriting them.

#include "ported/camera/original_field_camera.h"
#include "ported/entity/original_entity.h"

#include <cstdint>

namespace orphen::ported::battle
{

  // fGpffff877c and fGpffff8780 (0x3526EC / 0x3526F0), both 2.3. The first is
  // FUN_0023DB98's give-up distance -- inside it the swing reports -1 and
  // FUN_0023C340 drops straight to the hold -- and the second is FUN_0023DE20's
  // "already on top of it" test.
  inline constexpr float kfGpffff877c_swingMinDistance = 2.3f;
  inline constexpr float kfGpffff8780_orbitCloseDistance = 2.3f;
  // fGpffff8784 (0x3526F4), 178 degrees. Added to the entry angle when the
  // player is already inside that distance, so the camera comes round the far
  // side rather than sitting in the player's face.
  inline constexpr float kfGpffff8784_orbitCloseFlip = 3.1066854f;
  // fGpffff8778 (0x3526E8), one degree. The bias on the angle the swing's pivot
  // is placed along.
  inline constexpr float kfGpffff8778_pivotBias = 0.0174533f;

  // DAT_00352668 (0x352668), 0.000192 radians a tick -- about 21 degrees a
  // second at the nominal 0x20 ticks. The hold's orbit rate.
  inline constexpr float kDAT_00352668_orbitRate = 0.000192f;
  // The two immediate arguments at 0x0023C808 / 0x0023C848: sixteen steps for
  // the swing, and 2500 thousandths -- 2.5 units -- for the hold's radius.
  inline constexpr std::int16_t kSwingSteps = 0x10;
  inline constexpr std::int16_t kOrbitDistanceMilli = 0x9C4;
  inline constexpr std::uint8_t kSwingMode = 6;
  inline constexpr std::uint8_t kOrbitMode = 10;

  // FUN_0023C340's held shot (0x0023C924-0x0023C9D4), FUN_0023E090 at 2.5
  // units either way. DAT_0035266C, 30 degrees off the victim's facing and no
  // turn ($f13 cleared); DAT_00352674/78, 90 degrees off a carrier's facing,
  // turning 0.0001134 radians a tick.
  inline constexpr std::int16_t kHeldDistanceMilli = 0x9C4;
  inline constexpr float kDAT_0035266c_heldAngle = 0.5235986709594727f;
  inline constexpr float kDAT_00352674_carrierAngle = 1.570796012878418f;
  inline constexpr float kDAT_00352678_carrierRate = 0.0001134463818743825f;

  // DAT_00571B80, the 0x70-byte camera workspace FUN_0023C340 clears with
  // FUN_00267E78 when it picks a new spline. Only the four fields the two
  // movers touch are modelled; the rest belongs to the parts of the battle
  // camera that are not ported.
  struct TargetCameraWork
  {
    // +0x00. The mode byte, and the first half of "is this request new". Both
    // movers write it: FUN_0023DB98 always clears it, so leaving the swing and
    // coming back to the orbit re-arms the orbit.
    std::uint8_t byte00_mode = 0;
    // +0x2C, read as a short against 1. 1 counts the orbit angle down, 2 up.
    std::uint16_t half2c_direction = 0;
    // +0x04. The orbit angle, in radians about the target.
    float float04_angle = 0.0f;
    // +0x34. The entity the mode was armed for -- the original keeps the
    // pointer, the port keeps the pool slot. A different target re-arms.
    std::int32_t int34_target = -1;

    // FUN_0023E790's fields. It reads +0x2C as the subject's *type*, the same
    // halfword FUN_0023DE20 keeps its direction in; the workspace is cleared
    // before either arms, so the two readings never meet.
    float float0c_lookHeight = 0.0f; // +0x0C: the subject's +0x28, while it keeps its type
    float float14_facing = 0.0f;     // +0x14: the subject's +0x5C when armed
    float float18_playerFacing = 0.0f; // +0x18: DAT_0058BF0C, the lead's +0x5C
    float float20_x = 0.0f;          // +0x20..+0x28: where the subject stood
    float float24_y = 0.0f;
    float float28_z = 0.0f;

    // +0x2E: FUN_0023E090's tick count since it armed, which it returns.
    // FUN_0023C340 reads it to time the held shot's screen smear.
    std::int16_t half2e_ticks = 0;

    // FUN_00267E78(0x571b80, 0x70).
    void FUN_00267e78_clear() { *this = TargetCameraWork{}; }
  };

  // FUN_0023E090 (0x0023E090): sit `distanceMilli / 1000` units off the
  // subject at `angle` past its own facing, one and a half heights up, looking
  // at its middle, and turn `rate` radians a tick. FUN_0023C340's held shot
  // and its per-action framing both use it. Returns the ticks since the mode
  // armed.
  //
  // Real argument order, off the call at 0x0023C93C: subject in $a0, distance
  // $a1, mode $a2, workspace $a3, angle $f12, rate $f13. The $f14 every caller
  // loads is never read.
  std::int16_t FUN_0023e090_frame_subject(orphen::ported::camera::OriginalFieldCamera &camera,
                                          const orphen::ported::entity::OriginalEntity &subject,
                                          float angle,
                                          float rate,
                                          std::int16_t distanceMilli,
                                          std::uint8_t mode,
                                          TargetCameraWork &work,
                                          std::int32_t DAT_003551f8_sceneEntry,
                                          std::int32_t frameTicks);

  // FUN_0023DB98. Puts the eye half a unit behind the player's head and turns
  // the look point one `steps`-th of the way onto the target, so a repeated
  // call converges. Returns -1 without moving the camera when the target is
  // closer than 2.3 units, which is FUN_0023C340's signal to skip the swing.
  std::int32_t FUN_0023db98_swing_look_to_target(
      orphen::ported::camera::OriginalFieldCamera &camera,
      const orphen::ported::entity::OriginalEntity &player,
      const orphen::ported::entity::OriginalEntity &target,
      std::int16_t steps,
      TargetCameraWork &work);

  // FUN_0023DE20. Installs a manual camera `distanceMilli / 1000` units from
  // the target, at one and a half times the player's height, looking at the
  // target's middle, and walks the angle by `rate` a tick. The direction is
  // chosen once, when the request is new, from which side of the player the
  // target is on.
  void FUN_0023de20_orbit_target(orphen::ported::camera::OriginalFieldCamera &camera,
                                 const orphen::ported::entity::OriginalEntity &player,
                                 const orphen::ported::entity::OriginalEntity &target,
                                 std::int32_t targetSlot,
                                 float entryOffset,
                                 float rate,
                                 std::int16_t distanceMilli,
                                 std::uint8_t mode,
                                 TargetCameraWork &work,
                                 std::uint32_t frameTicks);

  // DAT_003526E0 / DAT_003526E4 (fGpffff8770 / fGpffff8774): the close-up's
  // orbit rate, radians a tick, and a second rate FUN_0023DA10 passes in $f14
  // that FUN_0023E790 never reads.
  inline constexpr float kfGpffff8770_closeUpOrbitRate = 0.00016580623923800886f;
  // DAT_00352708 / DAT_0035270C: the "arrived" band on the eye's distance.
  inline constexpr float kDAT_00352708_arrivedLow = -0.30000001192092896f;
  inline constexpr float kDAT_0035270c_arrivedHigh = 0.30000001192092896f;

  // FUN_0023E790(angle $f12, rate $f13, subject a0, steps a1, mode a2, work
  // a3). Ghidra's prototype is shifted by the float arguments again; the call
  // at 0x0023DB34 is the reading this follows.
  //
  // On a new mode it arms the workspace off the subject: its position, facing
  // and type, and the starting angle. Two section-14 entries override that
  // angle to face a fixed point (entry 0x11 and entry 0x29). Every frame the
  // eye then closes `1 / (steps * frameTicks / 32)` of the way on a point 2.5
  // units out from the subject at the angle and a unit up, and in mode 7 the
  // angle walks by `rate` a tick and the eye's x/y go straight to the circle.
  // It looks at where the subject stood, half a unit above its height, and
  // returns whether the eye has arrived to within 0.3.
  bool FUN_0023e790_close_up(orphen::ported::camera::OriginalFieldCamera &camera,
                             const orphen::ported::entity::OriginalEntity &subject,
                             float angle,
                             float rate,
                             std::int16_t steps,
                             std::uint8_t mode,
                             TargetCameraWork &work,
                             std::int32_t DAT_003551f8_sceneEntry,
                             float DAT_0058bf0c_leadFacing,
                             std::int32_t frameTicks);

} // namespace orphen::ported::battle
