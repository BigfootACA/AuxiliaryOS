/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<asm.h>
#include<kernel/core/asm.h>

DECL_ASM_FUNC(arm64_spectre_bhb_loop)
	stp x29, x30, [sp, #-16]!
	mov w29, w0
	cbz w29, 2f
1:	b . + 4
	subs w29, w29, #1
	b.ne 1b
	cbz w1, 2f
	.inst 0xd50330ff
	b 3f
2:	dsb nsh
	isb
3:
	ldp x29, x30, [sp], #16
	ret
END_ASM_FUNC(arm64_spectre_bhb_loop)

DECL_ASM_FUNC(arm64_spectre_clearbhb)
	.inst 0xd50322df
	isb
	ret
END_ASM_FUNC(arm64_spectre_clearbhb)
