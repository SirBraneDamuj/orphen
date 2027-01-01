/*
 * Opcode 0xCA — set_map_fade_cap
 *
 * Original: FUN_00264500
 *
 * Reads one expression and stores its low byte into DAT_00355700,
 * the cap FUN_00209140 puts on every map primitive's fade. 0 is no cap, and
 * 1 to 3 skips the map altogether. Scripts use 3 to leave the characters
 * standing in black (s01_e015's flashback) and 0 to bring the room back.
 */

extern unsigned char DAT_00355700;
extern void          script_eval_expression(void *out);

int op_0xCA_set_map_fade_cap(void) {
    unsigned char buf[16];
    script_eval_expression(buf);
    DAT_00355700 = buf[0];
    return 0;
}
