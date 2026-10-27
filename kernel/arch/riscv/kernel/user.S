#include<asm.h>
#include<kernel/core/asm.h>
#define RISCV_SSTATUS_SPP 256

.section .text,"ax",@progbits
DECL_ASM_FUNC(arch_enter_user)
	csrw sepc,a0
	csrw sstatus,x0
	csrr t0,sstatus
	li t1,RISCV_SSTATUS_SPP
	csrc sstatus,t1
	csrw sscratch,sp
	mv sp,a1
	sret
END_ASM_FUNC(arch_enter_user)

DECL_ASM_FUNC(arch_user_return)
	mv sp,a0
	RISCV_LOAD t0,248(sp)
	csrw sepc,t0
	RISCV_LOAD t0,256(sp)
	csrw sstatus,t0
	RISCV_LOAD t0,24(sp)
	RISCV_LOAD t1,32(sp)
	RISCV_LOAD t2,40(sp)
	RISCV_LOAD t3,48(sp)
	RISCV_LOAD t4,56(sp)
	RISCV_LOAD t5,64(sp)
	RISCV_LOAD t6,72(sp)
	RISCV_LOAD a0,80(sp)
	RISCV_LOAD a1,88(sp)
	RISCV_LOAD a2,96(sp)
	RISCV_LOAD a3,104(sp)
	RISCV_LOAD a4,112(sp)
	RISCV_LOAD a5,120(sp)
	RISCV_LOAD a6,128(sp)
	RISCV_LOAD a7,136(sp)
	RISCV_LOAD s0,144(sp)
	RISCV_LOAD s1,152(sp)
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
	RISCV_LOAD sp,240(sp)
	sret
END_ASM_FUNC(arch_user_return)
