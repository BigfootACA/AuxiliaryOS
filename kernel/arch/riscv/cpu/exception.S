#include<asm.h>
#include<kernel/core/asm.h>
#include<context.h>

/* A 16 byte cpu_context header followed by cpu_context_riscv. */
#define FRAME_SIZE RISCV_CONTEXT_FRAME_SIZE

.section .text,"ax",@progbits
.balign 4
DECL_ASM_FUNC(arch_trap_vector)
	csrrw sp,sscratch,sp
	bnez sp,1f
	csrrw sp,sscratch,sp
1:
	addi sp,sp,-FRAME_SIZE
	RISCV_STORE t0,CTX_OFF_RISCV_X(5)(sp)
	csrr t0,sstatus
	andi t0,t0,256
	bnez t0,5f
	csrr t0,satp
	RISCV_STORE t0,CTX_OFF_RISCV_SATP(sp)
	la t0,riscv_kernel_satp
	RISCV_LOAD t0,0(t0)
	csrw satp,t0
	sfence.vma
	j 6f
5:
	RISCV_STORE zero,CTX_OFF_RISCV_SATP(sp)
6:
	li t0,6
	#if defined(__riscv_xlen)&&__riscv_xlen==32
	li t0,5
	#endif
	RISCV_STORE t0,0(sp)
	li t0,FRAME_SIZE-16
	RISCV_STORE t0,8(sp)
	#if defined(__riscv_xlen)&&__riscv_xlen==32
	RISCV_STORE zero,4(sp)
	RISCV_STORE zero,12(sp)
	#endif
	RISCV_STORE zero,CTX_OFF_RISCV_X(0)(sp)
	RISCV_STORE ra,CTX_OFF_RISCV_X(1)(sp)
	csrr t0,sscratch
	bnez t0,2f
	addi t0,sp,FRAME_SIZE
2:
	RISCV_STORE t0,CTX_OFF_RISCV_X(2)(sp)
	RISCV_STORE t0,CTX_OFF_RISCV_SP(sp)
	csrw sscratch,zero
	RISCV_STORE gp,CTX_OFF_RISCV_X(3)(sp)
	RISCV_STORE tp,CTX_OFF_RISCV_X(4)(sp)
	csrr t0,sstatus
	andi t0,t0,256
	bnez t0,8f
	RISCV_LOAD tp,FRAME_SIZE(sp)
8:
	RISCV_STORE t1,CTX_OFF_RISCV_X(6)(sp)
	RISCV_STORE t2,CTX_OFF_RISCV_X(7)(sp)
	RISCV_STORE s0,CTX_OFF_RISCV_X(8)(sp)
	RISCV_STORE s1,CTX_OFF_RISCV_X(9)(sp)
	RISCV_STORE a0,CTX_OFF_RISCV_X(10)(sp)
	RISCV_STORE a1,CTX_OFF_RISCV_X(11)(sp)
	RISCV_STORE a2,CTX_OFF_RISCV_X(12)(sp)
	RISCV_STORE a3,CTX_OFF_RISCV_X(13)(sp)
	RISCV_STORE a4,CTX_OFF_RISCV_X(14)(sp)
	RISCV_STORE a5,CTX_OFF_RISCV_X(15)(sp)
	RISCV_STORE a6,CTX_OFF_RISCV_X(16)(sp)
	RISCV_STORE a7,CTX_OFF_RISCV_X(17)(sp)
	RISCV_STORE s2,CTX_OFF_RISCV_X(18)(sp)
	RISCV_STORE s3,CTX_OFF_RISCV_X(19)(sp)
	RISCV_STORE s4,CTX_OFF_RISCV_X(20)(sp)
	RISCV_STORE s5,CTX_OFF_RISCV_X(21)(sp)
	RISCV_STORE s6,CTX_OFF_RISCV_X(22)(sp)
	RISCV_STORE s7,CTX_OFF_RISCV_X(23)(sp)
	RISCV_STORE s8,CTX_OFF_RISCV_X(24)(sp)
	RISCV_STORE s9,CTX_OFF_RISCV_X(25)(sp)
	RISCV_STORE s10,CTX_OFF_RISCV_X(26)(sp)
	RISCV_STORE s11,CTX_OFF_RISCV_X(27)(sp)
	RISCV_STORE t3,CTX_OFF_RISCV_X(28)(sp)
	RISCV_STORE t4,CTX_OFF_RISCV_X(29)(sp)
	RISCV_STORE t5,CTX_OFF_RISCV_X(30)(sp)
	RISCV_STORE t6,CTX_OFF_RISCV_X(31)(sp)
	csrr t0,sstatus
	RISCV_STORE t0,CTX_OFF_RISCV_SSTATUS(sp)
	csrr t0,sepc
	RISCV_STORE t0,CTX_OFF_RISCV_SEPC(sp)
	RISCV_STORE t0,CTX_OFF_RISCV_PC(sp)
	csrr t0,scause
	RISCV_STORE t0,CTX_OFF_RISCV_SCAUSE(sp)
	csrr t0,stval
	RISCV_STORE t0,CTX_OFF_RISCV_STVAL(sp)
	li t0,(3<<13)
	csrs sstatus,t0
	addi a0,sp,CTX_OFF_RISCV_FP
	call riscv_fp_save
	mv a0,sp
	csrr a1,scause
	call arch_trap_handler
	li t0,(1<<1)
	csrs sstatus,t0
	addi a0,sp,CTX_OFF_RISCV_FP
	call riscv_fp_restore
	RISCV_LOAD t0,CTX_OFF_RISCV_PC(sp)
	csrw sepc,t0
	RISCV_LOAD t0,CTX_OFF_RISCV_SSTATUS(sp)
	csrw sstatus,t0
	li t0,(3<<13)
	csrs sstatus,t0
	RISCV_LOAD t0,CTX_OFF_RISCV_SATP(sp)
	beqz t0,7f
	csrw satp,t0
	sfence.vma
7:
	csrr t0,sstatus
	andi t0,t0,256
	bnez t0,3f
	RISCV_STORE tp,FRAME_SIZE(sp)
	addi t0,sp,FRAME_SIZE
	csrw sscratch,t0
	j 4f
3:
	RISCV_STORE tp,CTX_OFF_RISCV_X(4)(sp)
	csrw sscratch,zero
4:
	RISCV_LOAD ra,CTX_OFF_RISCV_X(1)(sp)
	RISCV_LOAD gp,CTX_OFF_RISCV_X(3)(sp)
	RISCV_LOAD tp,CTX_OFF_RISCV_X(4)(sp)
	RISCV_LOAD t0,CTX_OFF_RISCV_X(5)(sp)
	RISCV_LOAD t1,CTX_OFF_RISCV_X(6)(sp)
	RISCV_LOAD t2,CTX_OFF_RISCV_X(7)(sp)
	RISCV_LOAD s0,CTX_OFF_RISCV_X(8)(sp)
	RISCV_LOAD s1,CTX_OFF_RISCV_X(9)(sp)
	RISCV_LOAD a0,CTX_OFF_RISCV_X(10)(sp)
	RISCV_LOAD a1,CTX_OFF_RISCV_X(11)(sp)
	RISCV_LOAD a2,CTX_OFF_RISCV_X(12)(sp)
	RISCV_LOAD a3,CTX_OFF_RISCV_X(13)(sp)
	RISCV_LOAD a4,CTX_OFF_RISCV_X(14)(sp)
	RISCV_LOAD a5,CTX_OFF_RISCV_X(15)(sp)
	RISCV_LOAD a6,CTX_OFF_RISCV_X(16)(sp)
	RISCV_LOAD a7,CTX_OFF_RISCV_X(17)(sp)
	RISCV_LOAD s2,CTX_OFF_RISCV_X(18)(sp)
	RISCV_LOAD s3,CTX_OFF_RISCV_X(19)(sp)
	RISCV_LOAD s4,CTX_OFF_RISCV_X(20)(sp)
	RISCV_LOAD s5,CTX_OFF_RISCV_X(21)(sp)
	RISCV_LOAD s6,CTX_OFF_RISCV_X(22)(sp)
	RISCV_LOAD s7,CTX_OFF_RISCV_X(23)(sp)
	RISCV_LOAD s8,CTX_OFF_RISCV_X(24)(sp)
	RISCV_LOAD s9,CTX_OFF_RISCV_X(25)(sp)
	RISCV_LOAD s10,CTX_OFF_RISCV_X(26)(sp)
	RISCV_LOAD s11,CTX_OFF_RISCV_X(27)(sp)
	RISCV_LOAD t3,CTX_OFF_RISCV_X(28)(sp)
	RISCV_LOAD t4,CTX_OFF_RISCV_X(29)(sp)
	RISCV_LOAD t5,CTX_OFF_RISCV_X(30)(sp)
	RISCV_LOAD t6,CTX_OFF_RISCV_X(31)(sp)
	RISCV_LOAD sp,CTX_OFF_RISCV_SP(sp)
	sret
END_ASM_FUNC(arch_trap_vector)
