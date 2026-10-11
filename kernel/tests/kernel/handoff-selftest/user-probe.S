/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<kernel/core/asm.h>
#include"user-probe.h"

.section .text,"ax",@progbits
.balign 16
DECL_ASM_FUNC(handoff_user_probe_start)
	mov x1, x0
	mov w2, #0
.Lcount:
	ldar w3, [x1]
	cbnz w3, .Lexit
	add w2, w2, #1
	str w2, [x1, #4]
	b .Lcount
.Lexit:
	mov x0, #0
	mov x8, #HANDOFF_PROBE_SYS_EXIT
	svc #0
.Lreturned:
	b .Lreturned
END_ASM_FUNC(handoff_user_probe_start)
DECL_ASM_VAR(handoff_user_probe_end)
END_ASM_VAR(handoff_user_probe_end)
