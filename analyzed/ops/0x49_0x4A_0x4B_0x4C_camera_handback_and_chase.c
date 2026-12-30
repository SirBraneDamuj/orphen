// analyzed/ops/0x49_0x4A_0x4B_0x4C_camera_handback_and_chase.c
// Original: FUN_0025e1f8 (0x49), FUN_0025e250 (0x4A), FUN_0025e420 (0x4B), FUN_0025e520 (0x4C)
//
// Four camera opcodes. An earlier version of this file called them a
// "projection / ray-casting system for entity targeting"; none of them is.
//
// 0x49 (FUN_0025e1f8): look at an entity
// - One expression, a pool slot. Below 0x100 it selects that entity
//   (DAT_00355044) and passes its +0x20/+0x24/+0x28 position to FUN_00217d10,
//   the script camera's look-at setter. FUN_00217d10 does nothing unless a
//   script camera is installed (cGpffffb6e1 == 0x23).
// - Ghidra prints the slot stride as 0xEC on an `undefined2` base; the pool
//   stride is 0x1D8.
// - No retail script uses it.
//
// 0x4A (FUN_0025e250): hand the camera back, and stage the chase camera
// - One inline byte, then six expressions over DAT_00352b80 (100000.0).
// - The six go to DAT_005721b8/bc/c0 (a goal point) and DAT_00355d0c/10/14.
//   DAT_00355d00/04 take DAT_0058be80/84, DAT_00355d08 takes
//   DAT_0058be88 - DAT_00352b84 (0.4), DAT_00355d18/1c are zeroed and
//   FUN_00218ea0 clears cGpffffad31. All of that is state for 0x4B below.
//   DAT_0058be80 is the eye the last frame was drawn from (FUN_0020bec8:43).
// - When the byte is non-zero: FUN_00217e18(0), then FUN_00217d70 with
//     eye     = lead.pos - distance * (cos facing, sin facing), raised by
//               distance * sin(pitch)
//     look-at = (lead.x, lead.y, lead +0x4C + lead +0x58)
//   where the lead is pool slot 0 outright (DAT_0058bed0 and friends),
//   facing is his +0x5C (DAT_0058bf0c), and distance / pitch are
//   DAT_00354c98 / DAT_00354c94 -- gp fGpffffad28 / uGpffffad24, the follow
//   camera's own setting (3.0 and 0.3665 as FUN_00216930 seeds them).
//   FUN_00271220 builds the title shot the same way.
// - 13 sites in 8 scenes (s03_e005, s04_e032, s06_e011, s06_e061, s07_e021,
//   s10_e013, s11_e011, s11_e014). Twelve are `4A 01` with six literal zeroes,
//   each followed by a 0x45 release: the cut lands behind the lead and the
//   follow camera carries on from there.
// - Checked on hardware at the end of s03_e005's arrival: lead at
//   (0.2769, -16.8109, 4.0) facing -1.5502, eye at (0.2158, -13.851, 5.045)
//   a few frames into the save prompt, against (0.2151, -13.8115, 5.075) from
//   the formula.
//
// 0x4B (FUN_0025e420): step the chase camera
// - No operands. Takes the eye's movement since the last call
//   (DAT_0058c0a8/ac against DAT_00355d00/04), aims 0.8 (DAT_00352b88) ahead
//   of the eye along that heading, and calls FUN_002189b0 with the goal
//   point, that look-at, and DAT_00355d0c / DAT_00355d10. DAT_00355d14 goes on
//   the stack as a ninth argument, the top speed; Ghidra drops it from the call
//   and prints it as in_stack_00000000 in the callee. Returns whether the
//   distance FUN_002189b0 reports is under DAT_00355d10.
// - FUN_002189b0 is not a ray cast. It builds a spline for the eye through
//   the follower navigation graph (FUN_00258c70, FUN_00266a78), latches
//   cGpffffad31 while it runs, moves DAT_0058c0a8 along it and eases the
//   look-at height.
// - FUN_00216608 is the two-argument length; its result is discarded here.
// - One scene uses it: s10_e013 at 0x1BD8, between a fade and a camera path,
//   to fly from Orphen to the next cage. (This used to say none did.)
//
// 0x4C (FUN_0025e520): set the camera roll
// - One expression (an angle; operand token 0x11 is degrees) over
//   DAT_00352b8c (100000.0) into DAT_0035564c.
// - DAT_0035564c is gp - 0x4924 with gp = 0x00359F70, i.e. `uGpffffb6dc`: the
//   roll FUN_0020bec8:49 feeds into the view matrix. It is the same global
//   FUN_002676d8 (opcode 0xBE's storm) rolls the camera with, and the one
//   FUN_00217fe8 seeds from a camera path's roll/zoom curve.
// - Scripts use it to put a banked camera back level. s01_e012 calls it
//   twice, both with a literal 0 and both right after a 0x45 release: at
//   0xb9a0, ending the storm roll, and at 0x67b3, ending the ~7 degree dutch
//   angle its close-up curve dialled in.

#include <stdint.h>
#include <stdbool.h>

typedef void (*bytecode_evaluator_t)(void *);
extern bytecode_evaluator_t FUN_0025c258; // expression evaluator

extern void FUN_00217d10(float x, float y, float z);   // script camera: set look-at
extern void FUN_00217d70(float ex, float ey, float ez,
                         float lx, float ly, float lz); // install a script camera
extern void FUN_00217e18(int restore);                 // release the script camera
extern void FUN_00218ea0(void);                        // cGpffffad31 = 0
extern float FUN_00216608(float x, float y);           // length
extern float FUN_00305408(float y, float x);           // atan2f
extern float FUN_00305130(float angle);                // cosf
extern float FUN_00305218(float angle);                // sinf
extern float FUN_002189b0(float goal_x, float goal_y, float goal_z,
                          float look_x, float look_y, float look_z,
                          float height, float stop_distance,
                          float max_step); // chase camera step

extern void *DAT_00355044;     // current selected entity
extern uint8_t DAT_0058beb0[]; // entity pool, 0x1D8 a slot; slot 0 is the lead
extern uint8_t *DAT_00355cd0;  // bytecode cursor

// Chase camera state. Written by 0x4A, read only by 0x4B.
extern float DAT_005721b8, DAT_005721bc, DAT_005721c0; // goal point
extern float DAT_00355d00, DAT_00355d04, DAT_00355d08; // previous eye x/y, and a height
extern float DAT_00355d0c;                             // height added to the goal
extern float DAT_00355d10;                             // stop distance
extern float DAT_00355d14;                             // top speed
extern uint32_t DAT_00355d18, DAT_00355d1c;

extern float DAT_0058c0a8, DAT_0058c0ac, DAT_0058c0b0; // camera eye
extern float DAT_0058be80, DAT_0058be84, DAT_0058be88;

// The lead, pool slot 0.
extern float DAT_0058bed0, DAT_0058bed4, DAT_0058bed8; // +0x20 position
extern float DAT_0058befc;                             // +0x4C ground height
extern float DAT_0058bf08;                             // +0x58 collision height
extern float DAT_0058bf0c;                             // +0x5C facing

extern float DAT_00354c94; // follow camera pitch setting (uGpffffad24)
extern float DAT_00354c98; // follow camera distance (fGpffffad28)

extern float DAT_00352b80; // 100000.0
extern float DAT_00352b84; // 0.4
extern float DAT_00352b88; // 0.8
extern float DAT_00352b8c; // 100000.0

extern float DAT_0035564c; // camera roll, uGpffffb6dc

uint64_t opcode_0x49_camera_look_at_entity(void)
{
  uint32_t index[4];

  FUN_0025c258(index);
  if (index[0] < 0x100)
  {
    uint8_t *entity = DAT_0058beb0 + index[0] * 0x1D8;
    DAT_00355044 = entity;
    FUN_00217d10(*(float *)(entity + 0x20), *(float *)(entity + 0x24), *(float *)(entity + 0x28));
  }
  return 0;
}

uint64_t opcode_0x4a_camera_behind_lead(void)
{
  int32_t value[6];
  uint8_t snap_behind_lead = *DAT_00355cd0;
  DAT_00355cd0 = DAT_00355cd0 + 1;

  for (int i = 0; i < 6; ++i)
  {
    FUN_0025c258(&value[i]);
  }

  DAT_005721b8 = (float)value[0] / DAT_00352b80;
  DAT_005721bc = (float)value[1] / DAT_00352b80;
  DAT_005721c0 = (float)value[2] / DAT_00352b80;
  DAT_00355d14 = (float)value[5] / DAT_00352b80;
  DAT_00355d0c = (float)value[3] / DAT_00352b80;
  DAT_00355d10 = (float)value[4] / DAT_00352b80;
  DAT_00355d08 = DAT_0058be88 - DAT_00352b84;
  DAT_00355d00 = DAT_0058be80;
  DAT_00355d04 = DAT_0058be84;
  DAT_00355d18 = 0;
  FUN_00218ea0();
  DAT_00355d1c = 0;

  if (snap_behind_lead != 0)
  {
    float facing = DAT_0058bf0c;
    FUN_00217e18(0);
    FUN_00217d70(DAT_0058bed0 - DAT_00354c98 * FUN_00305130(facing),
                 DAT_0058bed4 - DAT_00354c98 * FUN_00305218(facing),
                 DAT_0058bed8 + DAT_00354c98 * FUN_00305218(DAT_00354c94),
                 DAT_0058bed0, DAT_0058bed4, DAT_0058befc + DAT_0058bf08);
  }
  return 0;
}

bool opcode_0x4b_camera_chase_step(void)
{
  float ahead = DAT_00352b88;
  float dx = DAT_0058c0a8 - DAT_00355d00;
  float dy = DAT_0058c0ac - DAT_00355d04;

  FUN_00216608(dx, dy); // result discarded
  DAT_00355d00 = DAT_0058c0a8;
  DAT_00355d04 = DAT_0058c0ac;

  float heading = FUN_00305408(dy, dx);
  float look_x = DAT_0058c0a8 + FUN_00305130(heading) * ahead;
  float look_y = DAT_0058c0ac + FUN_00305218(heading) * ahead;

  float distance = FUN_002189b0(DAT_005721b8, DAT_005721bc, DAT_005721c0,
                                look_x, look_y, DAT_0058c0b0,
                                DAT_00355d0c, DAT_00355d10, DAT_00355d14);
  return distance < DAT_00355d10;
}

uint64_t opcode_0x4c_set_camera_roll(void)
{
  int32_t angle[4];

  FUN_0025c258(angle);
  DAT_0035564c = (float)angle[0] / DAT_00352b8c;
  return 0;
}
