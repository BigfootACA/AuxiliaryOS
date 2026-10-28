#include<asm.h>
#include<kernel/core/asm.h>
#include<kernel/soc/cpu.h>

.section .text,"ax",@progbits
DECL_ASM_FUNC(secondary_cpu_entry)
	csrw sie,zero
	csrw sscratch,zero
	li t0,(3<<13)
	csrs sstatus,t0
	RISCV_LOAD sp,CPU_OFF_STACK_PHYS_START(a1)
	mv s0,a1
	la t0,riscv_kernel_satp
	RISCV_LOAD t0,0(t0)
	csrw satp,t0
	sfence.vma
	RISCV_LOAD sp,CPU_OFF_STACK_VIRT_START(s0)
	RISCV_LOAD a0,CPU_OFF_INDEX(s0)
	la t0,cpus_virt_map
	#if __SIZEOF_POINTER__==8
	slli a0,a0,3
	#else
	slli a0,a0,2
	#endif
	add t0,t0,a0
	RISCV_LOAD tp,0(t0)
	call riscv_mmu_secondary_init
	call install_vectors
	li t0,2
	csrs sie,t0
	mv a0,tp
	call secondary_main
1:
	wfi
	j 1b
END_ASM_FUNC(secondary_cpu_entry)
