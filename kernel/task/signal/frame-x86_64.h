/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _SIGNAL_FRAME_X86_64_H
#define _SIGNAL_FRAME_X86_64_H
#include"signal-private.h"
struct sigcontext{
	uint64_t r8,r9,r10,r11,r12,r13,r14,r15;
	uint64_t rdi,rsi,rbp,rbx,rdx,rax,rcx,rsp,rip,rflags;
	uint16_t cs,gs,fs,ss;
	uint64_t error,vector,oldmask,cr2,fpstate,reserved[8];
};
struct k_stack_t{
	uint64_t ss_sp;
	int32_t ss_flags;
	uint32_t pad;
	uint64_t ss_size;
};
struct k_ucontext{
	uint64_t uc_flags,uc_link;
	struct k_stack_t uc_stack;
	struct sigcontext uc_mcontext;
	uint64_t uc_sigmask;
};
struct rt_sigframe{
	uint64_t pretcode;
	struct k_ucontext uc;
	struct k_siginfo info;
	uint8_t fpstate[512];
};
static_assert(sizeof(struct sigcontext)==256,"x86 sigcontext size mismatch");
static_assert(offsetof(struct rt_sigframe,uc)==8,"x86 ucontext offset mismatch");
static_assert(offsetof(struct rt_sigframe,fpstate)%16==8,"x86 signal FP alignment mismatch");
#define SIGNAL_FRAME_ALIGNMENT 8
extern const uint8_t signal_sigtramp[9];
extern void signal_frame_save(struct rt_sigframe*f,cpu_context*ctx,uint64_t mask);
extern void signal_frame_restore(struct rt_sigframe*f,cpu_context*ctx);
extern bool signal_frame_valid(const struct rt_sigframe*f,uintn_t address);
extern bool signal_context_supported(cpu_context*ctx);
extern uintn_t signal_context_sp(cpu_context*ctx);
extern void signal_context_enter(cpu_context*ctx,uintn_t frame_addr,int sig,uint64_t handler,uintn_t ret);
extern intn_t signal_context_return_value(cpu_context*ctx);
#endif
