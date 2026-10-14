/* SPDX-License-Identifier: LGPL-3.0-or-later */

.section .rodata.kexec_purgatory,"a",@progbits
.balign 16
.global kexec_purgatory_start
.global kexec_purgatory_end
.global kexec_purgatory_fdt
.global kexec_purgatory_kernel
kexec_purgatory_start:
	ldr x0, kexec_purgatory_fdt
	ldr x16, kexec_purgatory_kernel
	mov x1, #0
	mov x2, #0
	mov x3, #0
	br x16
.balign 8
kexec_purgatory_fdt:
	.quad 0
kexec_purgatory_kernel:
	.quad 0
kexec_purgatory_end:
.section .note.GNU-stack,"",@progbits
