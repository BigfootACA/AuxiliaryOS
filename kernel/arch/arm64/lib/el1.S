/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ARM64 EL1 registers read/write
 *
 */

#include<asm.h>
#include<kernel/core/asm.h>
#include<kernel/core/kernel.h>

DECL_ASM_FUNC(arm_enable_vfp_el1)
	push1(x0)
	mrs x0, cpacr_el1
	orr x0, x0, #CPACR_VFP_BITS
	msr cpacr_el1, x0
	isb
	pop1(x0)
	ret
END_ASM_FUNC(arm_enable_vfp_el1)

DECL_ASM_FUNC(arm_inv_tlb_el1)
	dsb ishst
	tlbi vmalle1is
	dsb ish
	/*
	 * VMALLE1IS architecturally includes the issuing PE, but keep an explicit
	 * local invalidation as well.  Apart from making the requirement obvious,
	 * this avoids retaining a negative walk-cache entry on implementations
	 * which only propagate the IS operation to the other PEs.  That otherwise
	 * leaves a newly published shared kernel mapping inaccessible on the CPU
	 * which installed it even though every descriptor is present in memory.
	 */
	tlbi vmalle1
	dsb nsh
	isb
	ret
END_ASM_FUNC(arm_inv_tlb_el1)

/*
 * A cpu installing the shared kernel tables during bring-up only needs to
 * discard its own reset-time translations.  Broadcasting VMALLE1IS here can
 * evict valid boot-cpu translations while their page-table cache maintenance
 * is still becoming visible.  Linux uses the same VMALLE1/NSH sequence for
 * local_flush_tlb_all() and secondary-cpu setup.
 */
DECL_ASM_FUNC(arm_inv_tlb_local_el1)
	dsb nshst
	tlbi vmalle1
	dsb nsh
	isb
	ret
END_ASM_FUNC(arm_inv_tlb_local_el1)

// input: $x0 = virtual address
// Invalidate one page of the EL1 translation regime across the inner
// shareable domain. tlbi takes bits 55:12 of the address, so shift the VA
// down by the page size. Used by the fault path, which must not flush the
// whole TLB for every page it populates.
DECL_ASM_FUNC(arm_inv_tlb_page_el1)
	push1(x1)
	lsr x1, x0, #12
	dsb ishst
	tlbi vaae1is, x1
	dsb ish
	isb
	pop1(x1)
	ret
END_ASM_FUNC(arm_inv_tlb_page_el1)

// input: $x0 = asid
DECL_ASM_FUNC(arm_inv_tlb_asid_el1)
	push1(x1)
	lsl x1, x0, #48
	dsb ishst
	tlbi aside1is, x1
	dsb ish
	isb
	pop1(x1)
	ret
END_ASM_FUNC(arm_inv_tlb_asid_el1)

DECL_ASM_FUNC(arm_elx_to_el1)
	push4(x0,x1,x29,x30)
	CHECK_EL(x0)
3:	bl arm_el3_to_el2
2:	mrs x0, hcr_el2
	tbnz x0, #27, 1f
	bl arm_el2_to_el1
1:	nop
	pop4(x0,x1,x29,x30)
	ret
END_ASM_FUNC(arm_elx_to_el1)

RW_SYSREG(vbar_el1,vbar_el1)
RW_SYSREG(actlr_el1,actlr_el1)
