/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<kernel/core/asm.h>
.section .rodata,"a"

.macro incbin dir, file
	.incbin "\dir\file"
.endm

.balign 8
DECL_ASM_VAR(panel_embedded_data)
	incbin OUTDIR /data/panel/embedded.bin
.Lpanel_embedded_end:
END_ASM_VAR(panel_embedded_data)
.balign 8
DECL_ASM_VAR64(panel_embedded_size,(.Lpanel_embedded_end - panel_embedded_data))
