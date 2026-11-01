#include<asm.h>
.section .text,"ax",@progbits
.globl syscall
.type syscall,@function
syscall:
	mv a7,a0
	mv a0,a1
	mv a1,a2
	mv a2,a3
	mv a3,a4
	mv a4,a5
	mv a5,a6
	ecall
	ret
.size syscall,.-syscall
.globl __clone
.type __clone,@function
__clone:
	mv t0,a0
	mv t1,a3
	mv a0,a2
	mv a2,a4
	mv a3,a6
	mv a4,a5
	li a7,220
	ecall
	bnez a0,1f
	mv a0,t1
	jr t0
1:
	ret
.size __clone,.-__clone
.globl __set_thread_pointer
.type __set_thread_pointer,@function
__set_thread_pointer:
	mv tp,a0
	ret
.size __set_thread_pointer,.-__set_thread_pointer
.globl __get_thread_pointer
.type __get_thread_pointer,@function
__get_thread_pointer:
	mv a0,tp
	ret
.size __get_thread_pointer,.-__get_thread_pointer
.globl setjmp
.type setjmp,@function
setjmp:
	RISCV_STORE s0,0*__SIZEOF_POINTER__(a0)
	RISCV_STORE s1,1*__SIZEOF_POINTER__(a0)
	RISCV_STORE s2,2*__SIZEOF_POINTER__(a0)
	RISCV_STORE s3,3*__SIZEOF_POINTER__(a0)
	RISCV_STORE s4,4*__SIZEOF_POINTER__(a0)
	RISCV_STORE s5,5*__SIZEOF_POINTER__(a0)
	RISCV_STORE s6,6*__SIZEOF_POINTER__(a0)
	RISCV_STORE s7,7*__SIZEOF_POINTER__(a0)
	RISCV_STORE s8,8*__SIZEOF_POINTER__(a0)
	RISCV_STORE s9,9*__SIZEOF_POINTER__(a0)
	RISCV_STORE s10,10*__SIZEOF_POINTER__(a0)
	RISCV_STORE s11,11*__SIZEOF_POINTER__(a0)
	RISCV_STORE sp,12*__SIZEOF_POINTER__(a0)
	RISCV_STORE ra,13*__SIZEOF_POINTER__(a0)
	li a0,0
	ret
.size setjmp,.-setjmp
.globl longjmp
.type longjmp,@function
longjmp:
	bnez a1,1f
	li a1,1
1:
	RISCV_LOAD s0,0*__SIZEOF_POINTER__(a0)
	RISCV_LOAD s1,1*__SIZEOF_POINTER__(a0)
	RISCV_LOAD s2,2*__SIZEOF_POINTER__(a0)
	RISCV_LOAD s3,3*__SIZEOF_POINTER__(a0)
	RISCV_LOAD s4,4*__SIZEOF_POINTER__(a0)
	RISCV_LOAD s5,5*__SIZEOF_POINTER__(a0)
	RISCV_LOAD s6,6*__SIZEOF_POINTER__(a0)
	RISCV_LOAD s7,7*__SIZEOF_POINTER__(a0)
	RISCV_LOAD s8,8*__SIZEOF_POINTER__(a0)
	RISCV_LOAD s9,9*__SIZEOF_POINTER__(a0)
	RISCV_LOAD s10,10*__SIZEOF_POINTER__(a0)
	RISCV_LOAD s11,11*__SIZEOF_POINTER__(a0)
	RISCV_LOAD sp,12*__SIZEOF_POINTER__(a0)
	RISCV_LOAD ra,13*__SIZEOF_POINTER__(a0)
	mv a0,a1
	ret
.size longjmp,.-longjmp
.globl __tls_get_addr
.type __tls_get_addr,@function
__tls_get_addr:
	li a0,0
	ret
.size __tls_get_addr,.-__tls_get_addr

.weak ldso_start
.type ldso_start,@function
ldso_start:
	unimp
.size ldso_start,.-ldso_start

.globl user_crt_start
.type user_crt_start,@function
user_crt_start:
	mv a0,sp
	call ldso_start
1:
	li a7,93
	ecall
	j 1b
.size user_crt_start,.-user_crt_start
