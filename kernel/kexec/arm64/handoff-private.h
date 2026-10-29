/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_KEXEC_ARM64_HANDOFF_PRIVATE_H
#define KERNEL_KEXEC_ARM64_HANDOFF_PRIVATE_H

#define KEXEC_ARM64_ORDER 4
#define KEXEC_ARM64_DATA_OFFSET 0x1000
#define KEXEC_ARM64_TABLE_OFFSET 0x2000
#define KEXEC_ARM64_VECTOR_OFFSET 0x6000
#define KEXEC_ARM64_MEMORY_SIZE 0x10000

#define KEXEC_ARM64_PC_OFFSET 8
#define KEXEC_ARM64_LEVEL_OFFSET 4
#define KEXEC_ARM64_SP_OFFSET 16
#define KEXEC_ARM64_X_OFFSET(n) (24+(n)*8)
#define KEXEC_ARM64_Q_OFFSET(n) (272+(n)*16)
#define KEXEC_ARM64_NZCV_OFFSET 784
#define KEXEC_ARM64_FPSR_OFFSET 792
#define KEXEC_ARM64_FPCR_OFFSET 796
#define KEXEC_ARM64_MMU_SCTLR_OFFSET 824
#define KEXEC_ARM64_MMU_TTBR0_OFFSET 832
#define KEXEC_ARM64_MMU_TTBR1_OFFSET 840
#define KEXEC_ARM64_MMU_TCR_OFFSET 848
#define KEXEC_ARM64_MMU_MAIR_OFFSET 856
#define KEXEC_ARM64_MMU_VBAR_OFFSET 864
#define KEXEC_ARM64_MMU_APPLY_OFFSET 872
#define KEXEC_ARM64_MOVE_COUNT_OFFSET 880
#define KEXEC_ARM64_MOVES_OFFSET 888
#define KEXEC_ARM64_MOVE_SIZE 24
#define KEXEC_ARM64_EL2_HCR_OFFSET 3960
#define KEXEC_ARM64_EL2_SCTLR_OFFSET 3968
#define KEXEC_ARM64_EL2_TCR_OFFSET 3976
#define KEXEC_ARM64_EL2_TTBR0_OFFSET 3984
#define KEXEC_ARM64_EL2_TTBR1_OFFSET 3992
#define KEXEC_ARM64_EL2_MAIR_OFFSET 4000
#define KEXEC_ARM64_EL2_VBAR_OFFSET 4008
#define KEXEC_ARM64_PSCI_OFFSET 4016
#define KEXEC_ARM64_SCTLR_MMU_OFF 0x30500800
#define KEXEC_ARM64_SCTLR_EL2_MMU_OFF 0x30c50830
#define KEXEC_ARM64_SCTLR_MMU_ENABLE (1<<0)
#define KEXEC_ARM64_SPSR_EL1H 0x3c5
#define KEXEC_ARM64_SPSR_EL2H 0x3c9
#define KEXEC_ARM64_EL2 2
#define KEXEC_ARM64_HCR_RW (1ULL<<31)
#define KEXEC_ARM64_HCR_E2H (1ULL<<34)
#define KEXEC_ARM64_HCR_TGE (1ULL<<27)
#define KEXEC_ARM64_CPTR_FPEN (3<<20)
#define KEXEC_ARM64_CPTR_TFP (1<<10)
#define KEXEC_ARM64_TCR_EL2_RES1 ((1ULL<<31)|(1ULL<<23))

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
	kexec_arm64_mmu mmu;
	uint64_t move_count;
	kexec_move moves[KEXEC_SEGMENT_LIMIT];
	kexec_arm64_el2_registers el2;
	uint64_t psci;
}kexec_arm64_control;

struct kexec_arm64_handoff{
	mm_pinned_region*memory;
	kexec_plan*plan;
	kexec_arm64_mmu mmu;
	kexec_arm64_el2_registers el2;
	mm_pinned_region*psci;
	uint64_t psci_bsp;
};

static_assert(sizeof(kexec_arm64_control)<=PAGE_SIZE,"ARM64 physical control record fits in one page");
static_assert(offsetof(kexec_target,pc)==KEXEC_ARM64_PC_OFFSET,"physical PC ABI");
static_assert(offsetof(kexec_target,level)==KEXEC_ARM64_LEVEL_OFFSET,"physical exception-level ABI");
static_assert(KEXEC_LEVEL_EL2==KEXEC_ARM64_EL2,"physical EL2 target encoding");
static_assert(offsetof(kexec_target,sp)==KEXEC_ARM64_SP_OFFSET,"physical SP ABI");
static_assert(offsetof(kexec_target,registers[0])==KEXEC_ARM64_X_OFFSET(0),"physical x0 ABI");
static_assert(offsetof(kexec_target,registers[30])==KEXEC_ARM64_X_OFFSET(30),"physical x30 ABI");
static_assert(offsetof(kexec_target,vectors[0])==KEXEC_ARM64_Q_OFFSET(0),"physical q0 ABI");
static_assert(offsetof(kexec_target,condition)==KEXEC_ARM64_NZCV_OFFSET,"physical NZCV ABI");
static_assert(offsetof(kexec_target,fpsr)==KEXEC_ARM64_FPSR_OFFSET,"physical FPSR ABI");
static_assert(offsetof(kexec_target,fpcr)==KEXEC_ARM64_FPCR_OFFSET,"physical FPCR ABI");
static_assert(offsetof(kexec_arm64_control,mmu.sctlr)==KEXEC_ARM64_MMU_SCTLR_OFFSET,"physical SCTLR ABI");
static_assert(offsetof(kexec_arm64_control,mmu.ttbr0)==KEXEC_ARM64_MMU_TTBR0_OFFSET,"physical TTBR0 ABI");
static_assert(offsetof(kexec_arm64_control,mmu.ttbr1)==KEXEC_ARM64_MMU_TTBR1_OFFSET,"physical TTBR1 ABI");
static_assert(offsetof(kexec_arm64_control,mmu.tcr)==KEXEC_ARM64_MMU_TCR_OFFSET,"physical TCR ABI");
static_assert(offsetof(kexec_arm64_control,mmu.mair)==KEXEC_ARM64_MMU_MAIR_OFFSET,"physical MAIR ABI");
static_assert(offsetof(kexec_arm64_control,mmu.vbar)==KEXEC_ARM64_MMU_VBAR_OFFSET,"physical VBAR ABI");
static_assert(offsetof(kexec_arm64_control,mmu.apply)==KEXEC_ARM64_MMU_APPLY_OFFSET,"physical MMU activation ABI");
static_assert(offsetof(kexec_arm64_control,move_count)==KEXEC_ARM64_MOVE_COUNT_OFFSET,"physical move count ABI");
static_assert(offsetof(kexec_arm64_control,moves)==KEXEC_ARM64_MOVES_OFFSET,"physical move list ABI");
static_assert(sizeof(kexec_move)==KEXEC_ARM64_MOVE_SIZE,"physical move entry ABI");
static_assert(offsetof(kexec_arm64_control,el2.hcr)==KEXEC_ARM64_EL2_HCR_OFFSET,"physical EL2 HCR ABI");
static_assert(offsetof(kexec_arm64_control,el2.sctlr)==KEXEC_ARM64_EL2_SCTLR_OFFSET,"physical EL2 SCTLR ABI");
static_assert(offsetof(kexec_arm64_control,el2.tcr)==KEXEC_ARM64_EL2_TCR_OFFSET,"physical EL2 TCR ABI");
static_assert(offsetof(kexec_arm64_control,el2.ttbr0)==KEXEC_ARM64_EL2_TTBR0_OFFSET,"physical EL2 TTBR0 ABI");
static_assert(offsetof(kexec_arm64_control,el2.ttbr1)==KEXEC_ARM64_EL2_TTBR1_OFFSET,"physical EL2 TTBR1 ABI");
static_assert(offsetof(kexec_arm64_control,el2.mair)==KEXEC_ARM64_EL2_MAIR_OFFSET,"physical EL2 MAIR ABI");
static_assert(offsetof(kexec_arm64_control,el2.vbar)==KEXEC_ARM64_EL2_VBAR_OFFSET,"physical EL2 VBAR ABI");
static_assert(offsetof(kexec_arm64_control,psci)==KEXEC_ARM64_PSCI_OFFSET,"physical PSCI entry ABI");

extern bool kexec_arm64_owns_el2(void);
extern int kexec_arm64_el2_format(const kexec_arm64_mmu*mmu,bool vhe,kexec_arm64_el2_registers*out);
extern int kexec_arm64_el2_tables(kexec_plan*plan,const kexec_arm64_mmu*mmu);
extern int kexec_arm64_el2_select(kexec_plan*plan,const kexec_arm64_mmu*mmu,bool vhe,kexec_arm64_el2_registers*out);
extern int kexec_arm64_el2_validate(kexec_arm64_handoff*handoff,const kexec_arm64_mmu*mmu,const kexec_arm64_el2_registers*el2);

extern const uint8_t kexec_arm64_trampoline_start[],kexec_arm64_trampoline_end[];
extern noreturn void kexec_arm64_install(uint64_t root,uint64_t entry,uint64_t control);

#endif
#endif
