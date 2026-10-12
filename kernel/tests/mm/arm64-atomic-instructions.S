/* SPDX-License-Identifier: LGPL-3.0-or-later */

.arch_extension lse
.section .rodata,"a",@progbits
.balign 4
.global arm64_atomic_lse_instructions
arm64_atomic_lse_instructions:
	ldadd x0, x2, [x1]
	ldclr x0, x2, [x1]
	ldeor x0, x2, [x1]
	ldset x0, x2, [x1]
	ldsmax x0, x2, [x1]
	ldsmin x0, x2, [x1]
	ldumax x0, x2, [x1]
	ldumin x0, x2, [x1]
	swp x0, x2, [x1]
	ldaddalb w0, w2, [x1]
	ldaddalh w0, w2, [x1]
	ldaddal w0, w2, [x1]
	ldaddal x0, x2, [x1]
	stadd x0, [x1]
.global arm64_atomic_cas_instructions
arm64_atomic_cas_instructions:
	cas x0, x2, [x1]
	casalb w0, w2, [x1]
	casalh w0, w2, [x1]
	casal w0, w2, [x1]
	casal x0, x2, [x1]
	caspal x0, x1, x2, x3, [x4]
	caspal w0, w1, w2, w3, [x4]
.global arm64_atomic_exclusive_instructions
arm64_atomic_exclusive_instructions:
	ldxr x2, [x0]
	add x3, x2, x1
	stxr w16, x3, [x0]
.global arm64_atomic_pair_instructions
arm64_atomic_pair_instructions:
	ldaxp x2, x3, [x0]
	add x2, x2, #1
	eor x3, x2, x4
	stlxp w16, x2, x3, [x0]
.global arm64_atomic_byte_instructions
arm64_atomic_byte_instructions:
	ldaxrb w2, [x0]
	add w3, w2, w1
	stlxrb w16, w3, [x0]
.global arm64_atomic_sp_instructions
arm64_atomic_sp_instructions:
	ldxr x2, [x0]
	add x3, x2, x1
	stxr w16, x3, [sp]
