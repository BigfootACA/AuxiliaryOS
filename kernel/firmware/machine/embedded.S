/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<kernel/core/asm.h>
.section .rodata,"a"

.macro incbin dir, file
	.incbin "\dir\file"
.endm

.balign 8
DECL_ASM_VAR(machine_embedded_data)
	incbin OUTDIR /data/machine/embedded.bin
.Lmachine_embedded_end:
END_ASM_VAR(machine_embedded_data)
.balign 8
DECL_ASM_VAR64(machine_embedded_size,(.Lmachine_embedded_end - machine_embedded_data))
