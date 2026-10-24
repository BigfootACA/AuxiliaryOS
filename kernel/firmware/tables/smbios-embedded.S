/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<kernel/core/asm.h>
.section .rodata,"a"

.macro incbin dir, file
	.incbin "\dir\file"
.endm

.balign 8
DECL_ASM_VAR(smbios_embedded_data)
	incbin OUTDIR /data/smbios/embedded.bin
.Lsmbios_embedded_end:
END_ASM_VAR(smbios_embedded_data)
.balign 8
DECL_ASM_VAR64(smbios_embedded_size,(.Lsmbios_embedded_end - smbios_embedded_data))
