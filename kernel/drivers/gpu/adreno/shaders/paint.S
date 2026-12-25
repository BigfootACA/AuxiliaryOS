/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * What utils/adreno-shaders makes of paint.comp, by its OP and the GPU's
 * generation: a program's code, then its constants. programs.h, written
 * along with them, says how each is run.
 */

	.section .rodata.adreno_paint,"a",%progbits

	.macro program symbol,file
	.balign 4
	.global \symbol\()_bin
	.type \symbol\()_bin,%object
\symbol\()_bin:
	.incbin "kernel/drivers/gpu/adreno/shaders/\file"
	.global \symbol\()_end
	.type \symbol\()_end,%object
\symbol\()_end:
	.size \symbol\()_bin,\symbol\()_end-\symbol\()_bin
	.endm

	.irp op,0,1,2,3,4,6,7,8,10,11,12,13,14
	program adreno_paint_\op,paint-\op\().bin
	program adreno_gen6_paint_\op,gen6/paint-\op\().bin
	program adreno_gen7_paint_\op,gen7/paint-\op\().bin
	.endr
