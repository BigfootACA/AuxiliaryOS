#include<kernel/core/asm.h>

.section .text,"ax",@progbits
DECL_ASM_FUNC(riscv_tlb_probe)
.globl riscv_tlb_probe_load
riscv_tlb_probe_load:
	ld a0,0(a0)
.globl riscv_tlb_probe_return
riscv_tlb_probe_return:
	ret
END_ASM_FUNC(riscv_tlb_probe)
