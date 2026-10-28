#include<call.h>

riscv_sbi_call arch_sbi_call(riscv_sbi_call call){
	register unsigned long a0 asm("a0")=call.a0;
	register unsigned long a1 asm("a1")=call.a1;
	register unsigned long a2 asm("a2")=call.a2;
	register unsigned long a3 asm("a3")=call.a3;
	register unsigned long a4 asm("a4")=call.a4;
	register unsigned long a5 asm("a5")=call.a5;
	register unsigned long a6 asm("a6")=call.fid;
	register unsigned long a7 asm("a7")=call.eid;
	/* OpenSBI returns with the FP state disabled; the kernel uses the F/D ABI. */
	asm volatile("csrs sstatus,%0"::"r"((unsigned long)(3<<13)));
	asm volatile("ecall":"+r"(a0),"+r"(a1),"+r"(a2),"+r"(a3),"+r"(a4),
		"+r"(a5),"+r"(a6),"+r"(a7)::"memory");
	asm volatile("csrs sstatus,%0"::"r"((unsigned long)(3<<13)));
	call.a0=a0;
	call.a1=a1;
	call.a2=a2;
	call.a3=a3;
	call.a4=a4;
	call.a5=a5;
	call.error=a0;
	call.value=a1;
	return call;
}
