/*
 * Opcode 0xB6 — bone_for_role (the file name is historical; it clears nothing)
 *
 * Original: FUN_00263c10
 *
 * Args: expr `selector`, expr `role`. Selects the entity through FUN_0025d6c0
 * (with the previous selection as the 0x100 fallback) and tail-returns
 * FUN_0020dd78(selected, role): the index of the first submesh of the entity's
 * model (+0x15c) whose byte +0x0B has `& 0xF == role`, or 0 if none does.
 * The compare is against the whole role, so a role above 0xF answers 0.
 *
 * It is an expression: s03_e006 passes it to 0x141 as the bone to attach a
 * prop to, `0x141(0, 0xB6(0, 7), 4, 0x26, 5)`.
 *
 * An earlier version of this note called FUN_0020dd78 "anim_stop_slot" and the
 * opcode a statement; the disassembly at 0x00263C40 (jal 0x0020dd78 with v0
 * left as the return) says otherwise.
 */

#include <stdint.h>

extern unsigned int uGpffffb0d4;
extern void script_eval_expression(void *out);
extern void script_select_entity(int i, void *prev);
extern long bone_for_role(unsigned int entity_u, unsigned long role); /* FUN_0020dd78 */

long op_0xB6_bone_for_role(void) {
    unsigned int previous = uGpffffb0d4;
    int selector, role;
    script_eval_expression(&selector);
    script_eval_expression(&role);
    script_select_entity(selector, (void *)(intptr_t)previous);
    return bone_for_role(uGpffffb0d4, role);
}
