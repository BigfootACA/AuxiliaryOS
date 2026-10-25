/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_TASK_SIGNAL_FRAME_AARCH64_H
#define KERNEL_TASK_SIGNAL_FRAME_AARCH64_H

#include"signal-private.h"

struct sigcontext{
	uint64_t fault_address;
	uint64_t regs[31];
	uint64_t sp;
	uint64_t pc;
	uint64_t pstate;
	// context records live in here, terminated by a null header
	uint8_t __reserved[4096] cdecl_attr(aligned(16));
};

struct k_stack_t{
	uint64_t ss_sp;
	int32_t ss_flags;
	uint32_t _pad;
	uint64_t ss_size;
};

struct k_ucontext{
	uint64_t uc_flags;
	uint64_t uc_link;
	struct k_stack_t uc_stack;
	uint64_t uc_sigmask;
	uint8_t __unused[1024/8-sizeof(uint64_t)];
	struct sigcontext uc_mcontext;
};

struct rt_sigframe{
	struct k_siginfo info;
	struct k_ucontext uc;
};

struct aarch64_ctx{
	uint32_t magic;
	uint32_t size;
};

#define FPSIMD_MAGIC 0x46508001
#define SVE_MAGIC 0x53564501
#define SVE_VL 16U

struct fpsimd_context{
	struct aarch64_ctx head;
	uint32_t fpsr;
	uint32_t fpcr;
	// two 64 bit halves rather than __uint128_t, which needs no alignment help
	uint64_t vregs[64];
};

struct sve_context{
	struct aarch64_ctx head;
	uint16_t vl;
	uint16_t flags;
	uint32_t reserved;
	uint8_t zregs[32][SVE_VL];
	uint8_t predicates[16][SVE_VL/8];
	uint8_t ffr[SVE_VL/8];
	uint8_t pad[14];
};

static_assert(sizeof(struct k_siginfo)==128,"siginfo size mismatch");
static_assert(sizeof(struct k_stack_t)==24,"stack_t size mismatch");
static_assert(offsetof(struct k_ucontext,uc_sigmask)==0x28,"uc_sigmask offset mismatch");
/*
 * 0xB0 and not 0xA8: __unused ends at 0xA8, but sigcontext is 16 byte
 * aligned through its __reserved member, so eight bytes of padding appear in
 * front of it. This is the offset a hand written layout gets wrong.
 */
static_assert(offsetof(struct k_ucontext,uc_mcontext)==0xB0,"uc_mcontext offset mismatch");
static_assert(sizeof(struct fpsimd_context)==528,"fpsimd_context size mismatch");
static_assert(sizeof(struct sve_context)==576,"sve_context size mismatch");

#define SIGNAL_FRAME_ALIGNMENT 16

extern const uint32_t signal_sigtramp[2];
extern void signal_frame_save(struct rt_sigframe*f,cpu_context*ctx,uint64_t mask);
extern void signal_frame_restore(struct rt_sigframe*f,cpu_context*ctx);
extern bool signal_context_supported(cpu_context*ctx);
extern uintn_t signal_context_sp(cpu_context*ctx);
extern void signal_context_enter(cpu_context*ctx,uintn_t frame_addr,int sig,uint64_t handler,uintn_t ret);
extern intn_t signal_context_return_value(cpu_context*ctx);

#endif
