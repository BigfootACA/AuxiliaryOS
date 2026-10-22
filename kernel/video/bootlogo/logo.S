#include<defines.h>
#include<kernel/core/asm.h>

/* The logo's coverage masks, rasterised by utils/gen-bootlogo from data/icons/auxiliaryos-logo.svg. */

.section .rodata,"a"

.macro incbin dir, file
	.incbin "\dir\file"
.endm

.balign 16
DECL_ASM_VAR(bootlogo_data)
	incbin OUTDIR /kernel/video/bootlogo/logo.bin
.Lbootlogo_data_end:
END_ASM_VAR(bootlogo_data)
.balign 8
DECL_ASM_VAR64(bootlogo_data_len,(.Lbootlogo_data_end - bootlogo_data))
