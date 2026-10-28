#include<asm.h>
.globl arch_spin_lock
arch_spin_lock:
1:	li t0,1
	amoswap.w.aq t1,t0,(a0)
	bnez t1,1b
	ret
.globl arch_spin_trylock
arch_spin_trylock:
	li t0,1
	amoswap.w.aq t1,t0,(a0)
	seqz a0,t1
	ret
.globl arch_spin_unlock
arch_spin_unlock:
	li t0,0
	amoswap.w.rl t1,t0,(a0)
	ret
.globl arm_inv_tlb_el1
.globl arm_inv_tlb_page_el1
arm_inv_tlb_el1:
arm_inv_tlb_page_el1:
	sfence.vma
	ret
.globl arch_flush_tlb_all
.globl arch_flush_tlb_page
arch_flush_tlb_all:
arch_flush_tlb_page:
	sfence.vma
	ret
