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
	RISCV_STORE t0,56(sp)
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
	RISCV_STORE zero,16(sp)
	RISCV_STORE ra,24(sp)
	csrr t0,sscratch
	bnez t0,2f
	addi t0,sp,FRAME_SIZE
2:
	RISCV_STORE t0,32(sp)
	RISCV_STORE t0,CTX_OFF_RISCV_SP(sp)
	csrw sscratch,zero
	RISCV_STORE gp,40(sp)
	RISCV_STORE tp,48(sp)
	csrr t0,sstatus
	andi t0,t0,256
	bnez t0,8f
	RISCV_LOAD tp,FRAME_SIZE(sp)
8:
	RISCV_STORE t1,64(sp)
	RISCV_STORE t2,72(sp)
	RISCV_STORE s0,80(sp)
	RISCV_STORE s1,88(sp)
	RISCV_STORE a0,96(sp)
	RISCV_STORE a1,104(sp)
	RISCV_STORE a2,112(sp)
	RISCV_STORE a3,120(sp)
	RISCV_STORE a4,128(sp)
	RISCV_STORE a5,136(sp)
	RISCV_STORE a6,144(sp)
	RISCV_STORE a7,152(sp)
	RISCV_STORE s2,160(sp)
	RISCV_STORE s3,168(sp)
	RISCV_STORE s4,176(sp)
	RISCV_STORE s5,184(sp)
	RISCV_STORE s6,192(sp)
	RISCV_STORE s7,200(sp)
	RISCV_STORE s8,208(sp)
	RISCV_STORE s9,216(sp)
	RISCV_STORE s10,224(sp)
	RISCV_STORE s11,232(sp)
	RISCV_STORE t3,240(sp)
	RISCV_STORE t4,248(sp)
	RISCV_STORE t5,256(sp)
	RISCV_STORE t6,264(sp)
	csrr t0,sstatus
	RISCV_STORE t0,272(sp)
	csrr t0,sepc
	RISCV_STORE t0,280(sp)
	RISCV_STORE t0,304(sp)
	csrr t0,scause
	RISCV_STORE t0,288(sp)
	csrr t0,stval
	RISCV_STORE t0,296(sp)
	li t0,(3<<13)
	csrs sstatus,t0
	addi a0,sp,CTX_OFF_RISCV_FP
	call riscv_fp_save
	mv a0,sp
	csrr a1,scause
	call arch_trap_handler
	addi a0,sp,CTX_OFF_RISCV_FP
	call riscv_fp_restore
	RISCV_LOAD t0,CTX_OFF_RISCV_PC(sp)
	csrw sepc,t0
	RISCV_LOAD t0,272(sp)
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
	RISCV_STORE tp,48(sp)
	csrw sscratch,zero
4:
	RISCV_LOAD ra,24(sp)
	RISCV_LOAD gp,40(sp)
	RISCV_LOAD tp,48(sp)
	RISCV_LOAD t0,56(sp)
	RISCV_LOAD t1,64(sp)
	RISCV_LOAD t2,72(sp)
	RISCV_LOAD s0,80(sp)
	RISCV_LOAD s1,88(sp)
	RISCV_LOAD a0,96(sp)
	RISCV_LOAD a1,104(sp)
	RISCV_LOAD a2,112(sp)
	RISCV_LOAD a3,120(sp)
	RISCV_LOAD a4,128(sp)
	RISCV_LOAD a5,136(sp)
	RISCV_LOAD a6,144(sp)
	RISCV_LOAD a7,152(sp)
	RISCV_LOAD s2,160(sp)
	RISCV_LOAD s3,168(sp)
	RISCV_LOAD s4,176(sp)
	RISCV_LOAD s5,184(sp)
	RISCV_LOAD s6,192(sp)
	RISCV_LOAD s7,200(sp)
	RISCV_LOAD s8,208(sp)
	RISCV_LOAD s9,216(sp)
	RISCV_LOAD s10,224(sp)
	RISCV_LOAD s11,232(sp)
	RISCV_LOAD t3,240(sp)
	RISCV_LOAD t4,248(sp)
	RISCV_LOAD t5,256(sp)
	RISCV_LOAD t6,264(sp)
	RISCV_LOAD sp,CTX_OFF_RISCV_SP(sp)
	sret
END_ASM_FUNC(arch_trap_vector)
