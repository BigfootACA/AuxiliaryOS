#ifndef KERNEL_TASK_SIGNAL_FRAME_RISCV_H
#define KERNEL_TASK_SIGNAL_FRAME_RISCV_H

#include"signal-private.h"

struct sigcontext{
	riscv_uintn_t regs[32];
	riscv_uintn_t sstatus,sepc,scause,stval,pc,sp;
};

struct k_stack_t{
	uintn_t ss_sp;
	int32_t ss_flags;
	uintn_t ss_size;
};

struct k_ucontext{
	uint32_t uc_flags;
	uint32_t uc_link;
	struct k_stack_t uc_stack;
	struct sigcontext uc_mcontext;
	uint64_t uc_sigmask;
	uintn_t uc_regspace[128] cdecl_attr(aligned(8));
};

struct rt_sigframe{
	struct k_siginfo info;
	struct k_ucontext uc;
	unsigned char retcode[24];
};

#define SIGNAL_FRAME_ALIGNMENT 16

extern const unsigned char signal_sigtramp[24];
extern void signal_frame_save(struct rt_sigframe*f,cpu_context*ctx,uint64_t mask);
extern void signal_frame_restore(struct rt_sigframe*f,cpu_context*ctx);
extern bool signal_context_supported(cpu_context*ctx);
extern uintn_t signal_context_sp(cpu_context*ctx);
extern void signal_context_enter(cpu_context*ctx,uintn_t frame_addr,int sig,uint64_t handler,uintn_t ret);
extern intn_t signal_context_return_value(cpu_context*ctx);

#endif
