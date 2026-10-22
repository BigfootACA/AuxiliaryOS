#include<defines.h>
#include<kernel/core/asm.h>

/*
 * The coverage masks utils/gen-bootlogo rasterised from data/icons:
 * auxiliaryos-logo.svg and auxiliaryos-wordmark.svg.
 */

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

.balign 16
DECL_ASM_VAR(bootlogo_wordmark_data)
	incbin OUTDIR /kernel/video/bootlogo/wordmark.bin
.Lbootlogo_wordmark_data_end:
END_ASM_VAR(bootlogo_wordmark_data)
.balign 8
DECL_ASM_VAR64(bootlogo_wordmark_data_len,(.Lbootlogo_wordmark_data_end - bootlogo_wordmark_data))
