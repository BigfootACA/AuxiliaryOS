/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_KEXEC_ARM64_HANDOFF_PRIVATE_H
#define KERNEL_KEXEC_ARM64_HANDOFF_PRIVATE_H

#define KEXEC_ARM64_ORDER 4
#define KEXEC_ARM64_DATA_OFFSET 0x1000
#define KEXEC_ARM64_TABLE_OFFSET 0x2000
#define KEXEC_ARM64_VECTOR_OFFSET 0x6000
#define KEXEC_ARM64_MEMORY_SIZE 0x10000

#define KEXEC_ARM64_PC_OFFSET 8
#define KEXEC_ARM64_SP_OFFSET 16
#define KEXEC_ARM64_X_OFFSET(n) (24+(n)*8)
#define KEXEC_ARM64_Q_OFFSET(n) (272+(n)*16)
#define KEXEC_ARM64_NZCV_OFFSET 784
#define KEXEC_ARM64_FPSR_OFFSET 792
#define KEXEC_ARM64_FPCR_OFFSET 796
#define KEXEC_ARM64_MOVE_COUNT_OFFSET 800
#define KEXEC_ARM64_MOVES_OFFSET 808
#define KEXEC_ARM64_MOVE_SIZE 24
#define KEXEC_ARM64_SCTLR_MMU_OFF 0x30500800
#define KEXEC_ARM64_SPSR_EL1H 0x3c5

#ifndef _ASM_FILE
#include"../kexec-private.h"
#include<kernel/core/kexec-arm64.h>
#include<kernel/mm/cache.h>
#include<mmu.h>
#include<platform.h>
#include<reference/current_el.h>
#include<reference/tcr.h>

typedef struct kexec_arm64_control{
	kexec_target target;
	uint64_t move_count;
	kexec_move moves[KEXEC_SEGMENT_LIMIT];
}kexec_arm64_control;

struct kexec_arm64_handoff{
	mm_pinned_region*memory;
	kexec_plan*plan;
};

static_assert(sizeof(kexec_arm64_control)<=PAGE_SIZE,"ARM64 physical control record fits in one page");
static_assert(offsetof(kexec_target,pc)==KEXEC_ARM64_PC_OFFSET,"physical PC ABI");
static_assert(offsetof(kexec_target,sp)==KEXEC_ARM64_SP_OFFSET,"physical SP ABI");
static_assert(offsetof(kexec_target,registers[0])==KEXEC_ARM64_X_OFFSET(0),"physical x0 ABI");
static_assert(offsetof(kexec_target,registers[30])==KEXEC_ARM64_X_OFFSET(30),"physical x30 ABI");
static_assert(offsetof(kexec_target,vectors[0])==KEXEC_ARM64_Q_OFFSET(0),"physical q0 ABI");
static_assert(offsetof(kexec_target,condition)==KEXEC_ARM64_NZCV_OFFSET,"physical NZCV ABI");
static_assert(offsetof(kexec_target,fpsr)==KEXEC_ARM64_FPSR_OFFSET,"physical FPSR ABI");
static_assert(offsetof(kexec_target,fpcr)==KEXEC_ARM64_FPCR_OFFSET,"physical FPCR ABI");
static_assert(offsetof(kexec_arm64_control,move_count)==KEXEC_ARM64_MOVE_COUNT_OFFSET,"physical move count ABI");
static_assert(offsetof(kexec_arm64_control,moves)==KEXEC_ARM64_MOVES_OFFSET,"physical move list ABI");
static_assert(sizeof(kexec_move)==KEXEC_ARM64_MOVE_SIZE,"physical move entry ABI");

extern const uint8_t kexec_arm64_trampoline_start[],kexec_arm64_trampoline_end[];
extern noreturn void kexec_arm64_install(uint64_t root,uint64_t entry,uint64_t control);

#endif
#endif
