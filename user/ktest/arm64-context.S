/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<kernel/core/asm.h>

.section .text,"ax"

.macro check_vector n
	movi v31.16b, #(\n+1)
	eor v31.16b, v31.16b, v\n\().16b
	umov x9, v31.d[0]
	umov x10, v31.d[1]
	orr x9, x9, x10
	cbnz x9, .Lbad_q\n
.endm

.macro check_context
	str q31, [sp, #416]
	.irp n,19,20,21,22,23,24,25,26,27,28,29,30
	mov x9, #(0x1000+\n)
	cmp x\n, x9
	b.ne .Lbad_gpr_\n
	.endr
	mov x9, sp
	ldr x10, [sp, #272]
	cmp x9, x10
	b.ne .Lbad_sp
	mrs x9, tpidr_el0
	ldr x10, [sp, #240]
	cmp x9, x10
	b.ne .Lbad_tls
	mrs x9, fpcr
	mov x10, #0x400000
	cmp x9, x10
	b.ne .Lbad_fpcr
	mrs x9, fpsr
	cmp x9, #8
	b.ne .Lbad_fpsr
	ldr x9, [sp, #280]
	cmp x9, #0x55a
	b.ne .Lbad_guard
	umov x9, v31.d[0]
	umov x10, v31.d[1]
	mov x11, #0x2020202020202020
	cmp x9, x11
	b.ne .Lbad_q31
	cmp x10, x11
	b.ne .Lbad_q31
	.irp n,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30
	check_vector \n
	.endr
	movi v31.16b, #32
.endm

.macro failure_entry
	.irp n,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30
	str x\n, [sp, #(512+8*\n)]
	.endr
	adr x9, .
	mrs x10, nzcv
	stp x9, x10, [sp, #440]
	ldr x9, [sp, #584]
	ldr x10, [sp, #592]
.endm

/* Raw Linux AArch64 syscalls keep the sentinels live without C ABI clobbers. */
DECL_ASM_FUNC(ktest_arm64_context_probe)
	sub sp, sp, #2048
	stp x19, x20, [sp, #0]
	stp x21, x22, [sp, #16]
	stp x23, x24, [sp, #32]
	stp x25, x26, [sp, #48]
	stp x27, x28, [sp, #64]
	stp x29, x30, [sp, #80]
	stp q8, q9, [sp, #96]
	stp q10, q11, [sp, #128]
	stp q12, q13, [sp, #160]
	stp q14, q15, [sp, #192]
	mrs x9, fpcr
	mrs x10, fpsr
	stp x9, x10, [sp, #224]
	mrs x9, tpidr_el0
	str x9, [sp, #240]
	str x0, [sp, #256]
	sxtw x1, w1
	str x1, [sp, #264]
	str x2, [sp, #304]
	str x3, [sp, #312]
	sxtw x4, w4
	str x4, [sp, #360]
	str x5, [sp, #376]
	str x6, [sp, #384]
	mov x9, sp
	str x9, [sp, #272]
	mov x9, #0x55a
	str x9, [sp, #280]
	str xzr, [sp, #288]
	mov x9, #0x4240
	movk x9, #15, lsl #16
	str x9, [sp, #296]
	.irp n,19,20,21,22,23,24,25,26,27,28,29,30
	mov x\n, #(0x1000+\n)
	.endr
	.irp n,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
	movi v\n\().16b, #(\n+1)
	.endr
	mov x9, #0x400000
	msr fpcr, x9
	mov x9, #8
	msr fpsr, x9
	str q31, [sp, #416]
	mov x0, #17
	mov x1, #0
	mov x2, #0
	mov x3, #0
	mov x4, #0
	mov x8, #220
	svc #0
	str x0, [sp, #248]
	tbnz x0, #63, .Lbad
	cbnz x0, .Lparent
	ldr x9, [sp, #360]
	str x9, [sp, #264]
.Lparent:
	check_context
.Lloop:
	mov x9, #20000
.Lspin:
	subs x9, x9, #1
	b.ne .Lspin
	mov x8, #172
	svc #0
	check_context
	ldr x9, [sp, #304]
	strb wzr, [x9]
	add x9, x9, #4096
	str x9, [sp, #304]
	check_context
	ldr x9, [sp, #376]
	cbz x9, .Lno_shared
	ldr x10, [x9]
	cmp x10, #0x55a
	b.ne .Lbad_shared
	check_context
.Lno_shared:
	ldr x9, [sp, #264]
	tbnz x9, #63, .Lno_io
	ldr x9, [sp, #384]
	cbnz x9, .Lblock_io
	mov x9, #24
	str x9, [sp, #456]
.Ltransaction:
	mov x9, #128
	str x9, [sp, #368]
.Lsend:
	ldr x0, [sp, #264]
	add x1, sp, #320
	mov x2, #32
	mov x8, #64
	svc #0
	check_context
	cmn x0, #4
	b.eq .Lsend
	cmn x0, #16
	b.eq .Lsend_busy
	cmn x0, #11
	b.eq .Lsend_busy
	cmp x0, #32
	b.ne .Lbad_io
	b .Lreceive
.Lsend_busy:
	ldr x9, [sp, #368]
	subs x9, x9, #1
	str x9, [sp, #368]
	b.eq .Lbad_io
	mov x8, #124
	svc #0
	check_context
	b .Lsend
.Lreceive:
	ldr x0, [sp, #264]
	add x1, sp, #320
	mov x2, #32
	mov x8, #63
	svc #0
	check_context
	cmn x0, #4
	b.eq .Lreceive
	cmn x0, #11
	b.ne .Lreceived
	ldr x9, [sp, #456]
	subs x9, x9, #1
	str x9, [sp, #456]
	b.ne .Ltransaction
.Lreceived:
	cmp x0, #32
	b.ne .Lbad_io
	b .Lno_io
.Lblock_io:
	ldr x0, [sp, #264]
	add x1, sp, #1024
	mov x2, #512
	mov x8, #63
	svc #0
	check_context
	cmn x0, #4
	b.eq .Lblock_io
	cmp x0, #512
	b.ne .Lbad_block
.Lno_io:
	mov x8, #124
	svc #0
	check_context
	add x0, sp, #288
	mov x1, #0
	mov x8, #101
	svc #0
	check_context
	ldr x9, [sp, #256]
	subs x9, x9, #1
	str x9, [sp, #256]
	b.ne .Lloop
	ldr x0, [sp, #248]
	b .Ldone
.Lbad:
	failure_entry
	mov x0, #-1
	b .Ldetail
	.irp n,19,20,21,22,23,24,25,26,27,28,29,30
.Lbad_gpr_\n:
	failure_entry
	mov x0, #-(100+\n)
	mov x9, x\n
	mov x10, #(0x1000+\n)
	b .Ldetail
	.endr
	.irp n,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
.Lbad_q\n:
	failure_entry
	mov x0, #-(200+\n)
	umov x9, v\n\().d[0]
	umov x10, v\n\().d[1]
	b .Ldetail
	.endr
.Lbad_sp:
	failure_entry
	mov x0, #-300
	b .Ldetail
.Lbad_tls:
	failure_entry
	mov x0, #-301
	b .Ldetail
.Lbad_fpcr:
	failure_entry
	mov x0, #-302
	b .Ldetail
.Lbad_fpsr:
	failure_entry
	mov x0, #-303
	mov x10, #8
	b .Ldetail
.Lbad_guard:
	failure_entry
	mov x0, #-304
	mov x10, #0x55a
	b .Ldetail
.Lbad_shared:
	failure_entry
	mov x0, #-305
	mov x9, x10
	mov x10, #0x55a
	b .Ldetail
.Lbad_io:
	failure_entry
	mov x9, x0
	mov x10, #32
	mov x0, #-400
	b .Ldetail
.Lbad_block:
	failure_entry
	mov x9, x0
	mov x10, #512
	mov x0, #-401
.Ldetail:
	ldr x11, [sp, #312]
	str x0, [x11]
	stp x9, x10, [x11, #8]
	mov x12, sp
	str x12, [x11, #24]
	add x12, sp, #512
	add x13, x11, #32
	mov x14, #31
.Lcopy_regs:
	ldr x15, [x12], #8
	str x15, [x13], #8
	subs x14, x14, #1
	b.ne .Lcopy_regs
	mov x12, sp
	str x12, [x11, #280]
	ldp x12, x13, [sp, #440]
	stp x12, x13, [x11, #288]
	mrs x12, tpidr_el0
	str x12, [x11, #304]
	mrs x12, fpcr
	mrs x13, fpsr
	stp x12, x13, [x11, #312]
	add x12, x11, #336
	.irp n,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30
	str q\n, [x12, #(16*\n)]
	.endr
	ldr q31, [sp, #416]
	str q31, [x12, #496]
.Ldone:
	ldr x9, [sp, #240]
	msr tpidr_el0, x9
	ldp x9, x10, [sp, #224]
	msr fpcr, x9
	msr fpsr, x10
	ldp q8, q9, [sp, #96]
	ldp q10, q11, [sp, #128]
	ldp q12, q13, [sp, #160]
	ldp q14, q15, [sp, #192]
	ldp x19, x20, [sp, #0]
	ldp x21, x22, [sp, #16]
	ldp x23, x24, [sp, #32]
	ldp x25, x26, [sp, #48]
	ldp x27, x28, [sp, #64]
	ldp x29, x30, [sp, #80]
	add sp, sp, #2048
	ret
END_ASM_FUNC(ktest_arm64_context_probe)

/* The signal frame, not a C epilogue, must restore the interrupted values. */
DECL_ASM_FUNC(ktest_arm64_context_handler)
	sub sp, sp, #32
	str x30, [sp]
	adrp x9, ktest_arm64_context_seen
	add x9, x9, :lo12:ktest_arm64_context_seen
	ldr w10, [x9]
	add w10, w10, #1
	str w10, [x9]
	mov x9, #4
	str x9, [sp, #8]
	.irp n,19,20,21,22,23,24,25,26,27,28,29
	mov x\n, #(0x2000+\n)
	.endr
	.irp n,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
	movi v\n\().16b, #(0x40+\n)
	.endr
	msr fpcr, xzr
	msr fpsr, xzr
.Lhandler_loop:
	mov x8, #124
	svc #0
	.irp n,19,20,21,22,23,24,25,26,27,28,29
	mov x9, #(0x2000+\n)
	cmp x\n, x9
	b.ne .Lhandler_bad
	.endr
	ldr x9, [sp, #8]
	subs x9, x9, #1
	str x9, [sp, #8]
	b.ne .Lhandler_loop
	b .Lhandler_done
.Lhandler_bad:
	adrp x9, ktest_arm64_context_bad
	add x9, x9, :lo12:ktest_arm64_context_bad
	mov w10, #1
	str w10, [x9]
.Lhandler_done:
	ldr x30, [sp]
	add sp, sp, #32
	ret
END_ASM_FUNC(ktest_arm64_context_handler)
