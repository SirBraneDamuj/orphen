/*
 * Opcode 0xAB — rebuild_follower_graph
 *
 * Original: FUN_00263148
 *
 * Bytecode layout: inline byte `mode`, then three expressions x/y/z, each
 * divided by DAT_00352ca0 (100000.0, the script coordinate scale).
 *
 * It rebuilds the follower navigation graph and does nothing else:
 *
 *   0x0026317c  bnez s0 -> skip    mode 0 only: FUN_00257fc0, wipe every record
 *   0x002631d4  jal  FUN_002582d0  flood the graph out from (x, y, z)
 *
 * FUN_00257fc0 walks the DAT_00355038 records (count iGpffffb718, 0x34 bytes
 * each) writing each one's own index and -1 into its links. FUN_002582d0 runs
 * one ground query at the point (FUN_00227798, result in DAT_00354d4e), stops
 * the machine through FUN_0026bfc0 if there is no floor there, and otherwise
 * flood-fills neighbours with FUN_00258080.
 *
 * Neither callee reads or writes the entity pool or the camera. This file used
 * to be called teleport_lead_to_xyz and described FUN_00257fc0 as "detach the
 * camera" and FUN_002582d0 as "teleport the lead and camera"; the port shipped
 * that, and reset the lead's facing and state on every call. All eleven retail
 * sites (s03_e005, s09_e012, s09_e022, s09_e032) pass the lead's own position
 * through opcode 0x53, which is why the point never looked wrong.
 *
 * Checked on hardware in s03_e005: after the 0xAB at 0x11CB the lead still
 * faces -1.5502, the heading he walked in on.
 */

extern unsigned char *script_byte_cursor;       /* DAT_00355cd0 */
extern void  script_eval_expression(void *out); /* FUN_0025c258 */
extern void  FUN_00257fc0(void);                /* wipe the follower graph */
extern void  FUN_002582d0(float x, float y, float z); /* flood it from a point */
extern float DAT_00352ca0;                      /* 100000.0 */

int op_0xAB_rebuild_follower_graph(void) {
    char mode = (char)*script_byte_cursor++;
    int  x, y, z;
    script_eval_expression(&x);
    script_eval_expression(&y);
    script_eval_expression(&z);
    if (mode == 0) FUN_00257fc0();
    FUN_002582d0((float)x / DAT_00352ca0,
                 (float)y / DAT_00352ca0,
                 (float)z / DAT_00352ca0);
    return 0;
}
