#ifndef _RISCV_SHARED_SMCCC_H
#define _RISCV_SHARED_SMCCC_H
#include<riscv-smccc.h>
#ifndef _ASM_FILE
typedef struct {unsigned long a0,a1,a2,a3,a4,a5,a6,a7;} arm_smccc_res;
#endif
#define SMCCC_RET_NOT_SUPPORTED (-1)
#ifndef _ASM_FILE
static inline void arm_smccc_smc(unsigned long a0,unsigned long a1,
	unsigned long a2,unsigned long a3,unsigned long a4,unsigned long a5,
	unsigned long a6,unsigned long a7,arm_smccc_res*res){
	register unsigned long r0 asm("a0")=a0;
	register unsigned long r1 asm("a1")=a1;
	register unsigned long r2 asm("a2")=a2;
	register unsigned long r3 asm("a3")=a3;
	register unsigned long r4 asm("a4")=a4;
	register unsigned long r5 asm("a5")=a5;
	register unsigned long r6 asm("a6")=a6;
	register unsigned long r7 asm("a7")=a7;
	asm volatile("ecall":"+r"(r0),"+r"(r1),"+r"(r2),"+r"(r3),"+r"(r4),
		"+r"(r5),"+r"(r6),"+r"(r7)::"memory");
	if(res)res->a0=r0,res->a1=r1,res->a2=r2,res->a3=r3,res->a4=r4,
		res->a5=r5,res->a6=r6,res->a7=r7;
}
#endif
#define ARM_SMCCC_SMC_32 0
#define ARM_SMCCC_SMC_64 1
#define ARM_SMCCC_FAST_CALL 1
#define ARM_SMCCC_CALL_CONV_SHIFT 30
#define ARM_SMCCC_TYPE_SHIFT 31
#define ARM_SMCCC_OWNER_SHIFT 24
#define ARM_SMCCC_OWNER_MASK 0x3f
#define ARM_SMCCC_FUNC_MASK 0xffff
#define ARM_SMCCC_OWNER_VENDOR_HYP 6
#define ARM_SMCCC_CALL_VAL(type,conv,owner,func) \
	(((type)<<ARM_SMCCC_TYPE_SHIFT)|((conv)<<ARM_SMCCC_CALL_CONV_SHIFT)| \
	(((owner)&ARM_SMCCC_OWNER_MASK)<<ARM_SMCCC_OWNER_SHIFT)| \
	((func)&ARM_SMCCC_FUNC_MASK))
#endif
