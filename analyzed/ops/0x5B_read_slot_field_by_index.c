/*
 * Opcode 0x5B FUN_0025f1c8 — read a field of a map placement record
 *
 * Reads one expression (record index, low byte only) and one byte
 * field selector. The map's placement table is at DAT_003556e8, 0x10 per record:
 *   - field < 4 → return the signed byte at +0xC + field (lb: angle, group, id, param)
 *   - field ≥ 4 → return FUN_0030bd20(float_at(slot[+((field-4)*4)]) * scale)
 *                 where scale = DAT_00352bc4 (packs float → fixed for script).
 *
 * Fields 4, 5, 6 are x, y, z. s11_e011 uses them to put its slabs back.
 */

extern void FUN_0025c258(void *);
extern unsigned short FUN_0030bd20(float);
extern unsigned char *DAT_00355cd0;
extern int DAT_003556e8;
extern float DAT_00352bc4;

unsigned int op_0x5B_read_slot_field(void)
{
  unsigned char idx[16];
  FUN_0025c258(idx);
  unsigned char field = *DAT_00355cd0++;
  int entry = DAT_003556e8 + (unsigned)idx[0] * 0x10;
  if (field < 4)
    return (int)*(signed char *)(entry + 0xC + field);
  return FUN_0030bd20(*(float *)(entry + (field - 4) * 4) * DAT_00352bc4);
}
