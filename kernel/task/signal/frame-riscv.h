#ifndef KERNEL_TASK_SIGNAL_FRAME_RISCV_H
#define KERNEL_TASK_SIGNAL_FRAME_RISCV_H

#include"signal-private.h"

struct sigcontext{
	riscv_uintn_t regs[32];
	union{
		struct{uint64_t f[32];uint32_t fcsr;}d;
		struct{uint64_t f[64];uint32_t fcsr,reserved[3];}q cdecl_attr(aligned(16));
	}fp;
};

struct k_stack_t{
	uintn_t ss_sp;
	int32_t ss_flags;
#if WORD_SIZE==8
	uint32_t _pad;
#endif
	uintn_t ss_size;
};

struct k_ucontext{
	uintn_t uc_flags;
	uintn_t uc_link;
	struct k_stack_t uc_stack;
	uint64_t uc_sigmask cdecl_attr(packed);
	uint8_t __unused[128-sizeof(uint64_t)];
	struct sigcontext uc_mcontext;
};

struct rt_sigframe{
	struct k_siginfo info;
	struct k_ucontext uc;
};

#define SIGNAL_FRAME_ALIGNMENT 16

extern const unsigned char signal_sigtramp[24];
extern void signal_frame_save(struct rt_sigframe*f,cpu_context*ctx,uint64_t mask);
extern void signal_frame_restore(struct rt_sigframe*f,cpu_context*ctx);
extern bool signal_frame_valid(const struct rt_sigframe*f,uintn_t address);
extern void signal_fp_save(void*state);
extern void signal_fp_restore(const void*state);
extern bool signal_context_supported(cpu_context*ctx);
extern uintn_t signal_context_sp(cpu_context*ctx);
extern void signal_context_enter(cpu_context*ctx,uintn_t frame_addr,int sig,uint64_t handler,uintn_t ret);
extern intn_t signal_context_return_value(cpu_context*ctx);

#endif
