/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef CORO_CONTEXT_H
#define CORO_CONTEXT_H

#ifndef __ASSEMBLER__
#include<stdint.h>
#include<stddef.h>

typedef struct coro_context{
#if defined(__aarch64__)
	uint64_t x[12],sp,d[8],fpcr,fpsr;
#elif defined(__arm__)
	uint32_t r[8],sp,lr;
#ifdef __ARM_FP
	uint64_t d[8];
	uint32_t fpscr;
#endif
#elif defined(__x86_64__)
	uint64_t gpr[6],sp;
	uint32_t mxcsr,pad;
	uint8_t x87[32];
#elif defined(__riscv) && defined(__riscv_xlen) && __riscv_xlen == 64
	uint64_t s[12],sp,ra,fs[12];
	uint32_t fcsr,pad;
#elif defined(__riscv) && defined(__riscv_xlen) && __riscv_xlen == 32
	uint32_t s[12],sp,ra;
#if defined(__riscv_flen) && __riscv_flen == 64
	uint64_t fs[12];
	uint32_t fcsr;
#elif defined(__riscv_flen) && __riscv_flen == 32
	uint32_t fs[12],fcsr;
#endif
#else
#error unsupported coroutine architecture
#endif
}coro_context;

typedef struct coro_frame{
	coro_context context;
	int error,h_error;
}coro_frame;

#if defined(__aarch64__)
_Static_assert(offsetof(coro_context,sp)==96,"context SP offset");
_Static_assert(offsetof(coro_context,fpcr)==168,"context FPCR offset");
#elif defined(__arm__)
_Static_assert(offsetof(coro_context,sp)==32,"context SP offset");
_Static_assert(offsetof(coro_context,lr)==36,"context LR offset");
#ifdef __ARM_FP
_Static_assert(offsetof(coro_context,d)==40,"context D8 offset");
_Static_assert(offsetof(coro_context,fpscr)==104,"context FPSCR offset");
#endif
#elif defined(__x86_64__)
_Static_assert(offsetof(coro_context,sp)==48,"context SP offset");
_Static_assert(offsetof(coro_context,x87)==64,"context x87 offset");
#elif defined(__riscv) && defined(__riscv_xlen) && __riscv_xlen == 64
_Static_assert(offsetof(coro_context,sp)==96,"context SP offset");
_Static_assert(offsetof(coro_context,fcsr)==208,"context FCSR offset");
#elif defined(__riscv) && defined(__riscv_xlen) && __riscv_xlen == 32
_Static_assert(offsetof(coro_context,sp)==48,"context SP offset");
_Static_assert(offsetof(coro_context,ra)==52,"context RA offset");
#ifdef __riscv_flen
_Static_assert(offsetof(coro_context,fs)==56,"context FS0 offset");
_Static_assert(offsetof(coro_context,fcsr)==56+12*(__riscv_flen/8),"context FCSR offset");
#endif
#endif

typedef struct coro_stack{
	void*mapping;
	void*base;
	size_t length,size;
}coro_stack;

extern int __coro_stack_create(coro_stack*stack,size_t size);
extern void __coro_stack_destroy(coro_stack*stack);
extern void __coro_context_init(coro_context*ctx,coro_stack*stack,
	void(*entry)(void*),void*arg);
extern void __coro_context_switch(coro_context*from,coro_context*to);
extern void __coro_switch(coro_frame*from,coro_frame*to);
extern void __coro_bootstrap(void);
extern void*__pthread_coro_get(void);
extern void __pthread_coro_set(void*loop);
#endif
#endif
