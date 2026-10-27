/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _X86_64_CONTEXT_H
#define _X86_64_CONTEXT_H
#define ARCH_TASK_STACK_ALIGN 8
#define X86_CONTEXT_SIZE 704
#define X86_CONTEXT_FRAME_SIZE 720
#define X86_TRAP_PREFIX (X86_CONTEXT_FRAME_SIZE+8)
#define X86_TRAP_RIP (X86_TRAP_PREFIX+16)
#define X86_TRAP_CS (X86_TRAP_PREFIX+24)
#define X86_TRAP_FLAGS (X86_TRAP_PREFIX+32)
#define X86_TRAP_SP (X86_TRAP_PREFIX+40)
#define X86_TRAP_SS (X86_TRAP_PREFIX+48)
#define X86_TRAP_SIZE (X86_TRAP_PREFIX+56)
#define CTX_OFF_X86_64 16
#define CTX_OFF_RBX 16
#define CTX_OFF_RBP 24
#define CTX_OFF_R12 32
#define CTX_OFF_R13 40
#define CTX_OFF_R14 48
#define CTX_OFF_R15 56
#define CTX_OFF_RSP 64
#define CTX_OFF_RIP 72
#define CTX_OFF_RFLAGS 80
#define CTX_OFF_FX 208
#ifndef _ASM_FILE
#include<defines.h>
#include<stdint.h>
#include<stddef.h>
typedef struct cpu_context_x86_64{
	uint64_t rbx,rbp,r12,r13,r14,r15,rsp,rip,rflags;
	uint64_t rax,rcx,rdx,rsi,rdi,r8,r9,r10,r11;
	uint64_t cs,ss,vector,error,cr2;
	uint8_t fx[512] cdecl_attr(aligned(16));
}cpu_context_x86_64;
#define HAVE_cpu_context_x86_64
_Static_assert(offsetof(cpu_context_x86_64,fx)==192,"fxsave alignment mismatch");
_Static_assert(sizeof(cpu_context_x86_64)==X86_CONTEXT_SIZE,"x86 context size mismatch");
#endif
#endif
