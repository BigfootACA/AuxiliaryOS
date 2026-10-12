/* SPDX-License-Identifier: LGPL-3.0-or-later */

.section .rodata,"a",@progbits
.balign 4
.global arm64_memory_test_instructions
.global arm64_memory_test_instructions_end
arm64_memory_test_instructions:
	ldr x0, [x1]
	ldr w0, [x1]
	ldrsb x0, [x1]
	ldrsb w0, [x1]
	ldrsw x0, .+16
	ldpsw x0, x2, [x1, #8]
	ldp x0, x2, [x1], #16
	stp x0, x2, [x1, #-16]!
	ldr x0, [x1, #8]!
	str x0, [x1], #-8
	ldursh x0, [x1, #-3]
	ldtr w0, [x1, #4]
	ldr x0, [x1, w2, uxtw #3]
	ldr w0, [x1, w2, sxtw #2]
	ldr x0, [x1, x2, sxtx #3]
	ldr x0, [x1, x2, lsl #3]
	ldr x0, [sp, #16]
	str xzr, [x1]
	ldr xzr, [x1]
	ldr q0, [x1, x2, lsl #4]
	str q0, [x1], #16
	ldp q0, q1, [x1]
	ldr b0, [x1]
	ldar x0, [x1]
	stlr w0, [x1]
	ldarh w0, [x1]
	ldr s0, .+16
	prfm pldl1keep, [x1, #8]
	ldaxr x0, [x1]
	.inst 0x7dc00020 /* reserved SIMD width above16 bytes */
	.inst 0xf8200022 /* LDADD X0,X2,[X1], not an ordinary STR */
	st1 {v0.16b-v1.16b}, [x1], #32
	ld1 {v0.16b-v3.16b}, [x1], x2
	ld2 {v0.8h, v1.8h}, [x1]
	st3 {v0.4s-v2.4s}, [x1]
	ld1 {v0.b}[9], [x1]
	ld2r {v0.2d, v1.2d}, [x1], #16
	st1 {v0.d}[1], [x1], x2
	ld1 {v0.8b-v3.8b}, [x1]
	st1 {v31.16b, v0.16b}, [x1]
	.inst 0x0c400c20 /* reserved LD4 of four1D registers */
arm64_memory_test_instructions_end:
