/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_TASK_SIGNAL_FRAME_ARM_H
#define KERNEL_TASK_SIGNAL_FRAME_ARM_H

#include"signal-private.h"

struct sigcontext{
	uint32_t trap_no;
	uint32_t error_code;
	uint32_t oldmask;
	union{
		struct{
			uint32_t arm_r0;
			uint32_t arm_r1;
			uint32_t arm_r2;
			uint32_t arm_r3;
			uint32_t arm_r4;
			uint32_t arm_r5;
			uint32_t arm_r6;
			uint32_t arm_r7;
			uint32_t arm_r8;
			uint32_t arm_r9;
			uint32_t arm_r10;
			uint32_t arm_fp;
			uint32_t arm_ip;
		};
		uint32_t regs[13];
	};
	uint32_t arm_sp;
	uint32_t arm_lr;
	uint32_t arm_pc;
	uint32_t arm_cpsr;
	uint32_t fault_address;
};

struct k_stack_t{
	uint32_t ss_sp;
	int32_t ss_flags;
	uint32_t ss_size;
};

struct k_ucontext{
	uint32_t uc_flags;
	uint32_t uc_link;
	struct k_stack_t uc_stack;
	struct sigcontext uc_mcontext;
	uint64_t uc_sigmask;
	uint32_t uc_regspace[128] cdecl_attr(aligned(8));
};

struct rt_sigframe{
	struct k_siginfo info;
	struct k_ucontext uc;
	uint32_t retcode[2];
};

struct arm_vfp_sigframe{
	uint32_t magic,size;
	uint64_t regs[32];
	uint32_t fpscr,pad,fpexc,fpinst,fpinst2,tail;
};
static_assert(sizeof(struct arm_vfp_sigframe)==288,"ARM VFP signal frame size mismatch");

static_assert(sizeof(struct k_siginfo)==128,"siginfo size mismatch");
static_assert(offsetof(struct k_siginfo,fault.si_addr)==0x0C,"siginfo address offset mismatch");
static_assert(sizeof(struct sigcontext)==84,"sigcontext size mismatch");
static_assert(offsetof(struct sigcontext,arm_r0)==0x0C,"sigcontext r0 offset mismatch");
static_assert(offsetof(struct sigcontext,arm_sp)==0x40,"sigcontext sp offset mismatch");
static_assert(offsetof(struct sigcontext,arm_cpsr)==0x4C,"sigcontext cpsr offset mismatch");
static_assert(sizeof(struct k_stack_t)==12,"stack_t size mismatch");
static_assert(offsetof(struct k_ucontext,uc_mcontext)==0x14,"uc_mcontext offset mismatch");
static_assert(offsetof(struct k_ucontext,uc_sigmask)==0x68,"uc_sigmask offset mismatch");
static_assert(offsetof(struct k_ucontext,uc_regspace)==0x70,"uc_regspace offset mismatch");
static_assert(sizeof(struct k_ucontext)==0x270,"ucontext size mismatch");
static_assert(offsetof(struct rt_sigframe,uc)==0x80,"rt_sigframe ucontext offset mismatch");
static_assert(offsetof(struct rt_sigframe,retcode)==0x2F0,"rt_sigframe retcode offset mismatch");
static_assert(sizeof(struct rt_sigframe)==0x2F8,"rt_sigframe size mismatch");

#define SIGNAL_FRAME_ALIGNMENT 8

extern const uint32_t signal_sigtramp[2];
extern void signal_frame_save(struct rt_sigframe*f,cpu_context*ctx,uint64_t mask);
extern void signal_frame_restore(struct rt_sigframe*f,cpu_context*ctx);
extern bool signal_context_supported(cpu_context*ctx);
extern uintn_t signal_context_sp(cpu_context*ctx);
extern void signal_context_enter(cpu_context*ctx,uintn_t frame_addr,int sig,uint64_t handler,uintn_t ret);
extern intn_t signal_context_return_value(cpu_context*ctx);

#endif
