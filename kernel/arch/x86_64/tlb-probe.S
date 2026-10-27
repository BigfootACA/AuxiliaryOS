/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<kernel/core/asm.h>
.text
DECL_ASM_FUNC(x86_tlb_probe)
.globl x86_tlb_probe_load,x86_tlb_probe_return
x86_tlb_probe_load:
	movq (%rdi),%rax
x86_tlb_probe_return:
	ret
END_ASM_FUNC(x86_tlb_probe)
.section .note.GNU-stack,"",@progbits
