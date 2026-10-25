/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<kernel/core/asm.h>
.arch armv9-a+sve2
.text

DECL_ASM_FUNC(gui_image_rgba_to_bgra_sve2)
	mov x3,#0
	dup z5.b,#0
1:	whilelo p0.s,x3,x2
	b.none 2f
	ld1w z0.s,p0/z,[x1,x3,lsl #2]
	lsr z1.s,z0.s,#16
	and z1.s,z1.s,#0xff
	lsl z2.s,z0.s,#16
	and z2.s,z2.s,#0xff0000
	mov z3.d,z0.d
	and z3.s,z3.s,#0xff00ff00
	eor3 z1.d,z1.d,z2.d,z3.d
	lsr z4.s,z0.s,#24
	cmpne p1.s,p0/z,z4.s,#0
	sel z1.s,p1,z1.s,z5.s
	st1w z1.s,p0,[x0,x3,lsl #2]
	incw x3
	b 1b
2:	ret
END_ASM_FUNC(gui_image_rgba_to_bgra_sve2)
