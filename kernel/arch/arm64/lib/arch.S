/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ARM64 registers read/write
 *
 */

#include<asm.h>
#include<kernel/core/asm.h>
#include<kernel/core/kernel.h>

EL_FUNC(arm_enable_vfp)
EL_RW_FUNC(vbar)
EL_RW_FUNC(actlr)
RW_SYSREG(daif,daif)
RW_SYSREG(cptr,cptr_el3)
RW_SYSREG(scr,scr_el3)
RW_SYSREG(hcr,hcr_el2)
RO_SYSREG(midr,midr_el1)
RW_SYSREG(cpacr,cpacr_el1)
RW_SYSREG(tpidr,tpidr_el0)
RW_SYSREG(tpidr_kernel,tpidr_el1)
RO_SYSREG(mpidr,mpidr_el1)
RO_SYSREG(cache_info,ctr_el0)
RW_SYSREG(cnt_hctl,cnthctl_el2)
RW_SYSREG(cntfrq,cntfrq_el0)
RO_SYSREG(cntpct,cntpct_el0)
RW_SYSREG(cntkctl,cntkctl_el1)
RW_SYSREG(cntp_tval,cntp_tval_el0)
RW_SYSREG(cntp_ctl,cntp_ctl_el0)
RW_SYSREG(cntv_tval,cntv_tval_el0)
RW_SYSREG(cntv_ctl,cntv_ctl_el0)
RO_SYSREG(cntvct,cntvct_el0)
RW_SYSREG(cntp_cval,cntp_cval_el0)
RW_SYSREG(cntv_cval,cntv_cval_el0)
RW_SYSREG(cntvoff,cntvoff_el2)
OUT_SYSREG(enable_async_abort,daifclr,#(DAIF_WR_ABORT_BIT))
OUT_SYSREG(disable_async_abort,daifset,#(DAIF_WR_ABORT_BIT))
OUT_SYSREG(enable_interrupts,daifclr,#(DAIF_WR_INT_BIT))
OUT_SYSREG(disable_interrupts,daifset,#(DAIF_WR_INT_BIT))
OUT_SYSREG(enable_irq,daifclr,#(DAIF_WR_IRQ_BIT))
OUT_SYSREG(disable_irq,daifset,#(DAIF_WR_IRQ_BIT))
OUT_SYSREG(enable_fiq,daifclr,#(DAIF_WR_FIQ_BIT))
OUT_SYSREG(disable_fiq,daifset,#(DAIF_WR_FIQ_BIT))
OUT_SYSREG(enable_exceptions, daifclr, #(DAIF_WR_ALL))
OUT_SYSREG(disable_exceptions,daifset,#(DAIF_WR_ALL))

DECL_ASM_FUNC(arm_data_mem_barrier)
	dmb sy
	ret
END_ASM_FUNC(arm_data_mem_barrier)

DECL_ASM_FUNC(arm_data_sync_barrier)
	dsb sy
	ret
END_ASM_FUNC(arm_data_sync_barrier)

DECL_ASM_FUNC(arm_ins_sync_barrier)
	isb
	ret
END_ASM_FUNC(arm_ins_sync_barrier)

DECL_ASM_FUNC(arm_inv_data_cache_by_mva)
	dc ivac, x0
	ret
END_ASM_FUNC(arm_inv_data_cache_by_mva)

DECL_ASM_FUNC(arm_clean_data_cache_by_mva)
	dc cvac, x0
	ret
END_ASM_FUNC(arm_clean_data_cache_by_mva)

DECL_ASM_FUNC(arm_clean_data_cache_to_pou_by_mva)
	dc cvau, x0
	ret
END_ASM_FUNC(arm_clean_data_cache_to_pou_by_mva)

DECL_ASM_FUNC(arm_clean_inv_data_cache_by_mva)
	dc civac, x0
	ret
END_ASM_FUNC(arm_clean_inv_data_cache_by_mva)

DECL_ASM_FUNC(arm_inv_ins_cache_to_pou_by_mva)
	ic ivau, x0
	ret
END_ASM_FUNC(arm_inv_ins_cache_to_pou_by_mva)

DECL_ASM_FUNC(cpu_freeze)
	msr daifset, #(DAIF_WR_ALL)
	isb
	1:
	wfi
	b 1b
END_ASM_FUNC(cpu_freeze)

DECL_ASM_FUNC(cpu_interrupt_enable)
	b arm_enable_interrupts
END_ASM_FUNC(cpu_interrupt_enable)

DECL_ASM_FUNC(cpu_interrupt_disable)
	b arm_disable_interrupts
END_ASM_FUNC(cpu_interrupt_disable)

/*
 * include/kernel/core/kernel.h declares these with the verb last. Provide them
 * under both names so calling the declared name links instead of failing
 * under -Wl,--no-undefined.
 */
DECL_ASM_FUNC(cpu_enable_interrupt)
	b arm_enable_interrupts
END_ASM_FUNC(cpu_enable_interrupt)

DECL_ASM_FUNC(cpu_disable_interrupt)
	b arm_disable_interrupts
END_ASM_FUNC(cpu_disable_interrupt)

DECL_ASM_FUNC(cpu_get_number)
	ldr x1, =0xff00ffffff
	mrs x0, mpidr_el1
	and x0, x0, x1
	ret
END_ASM_FUNC(cpu_get_number)

DECL_ASM_FUNC(cpu_get_id)
	mrs x0, midr_el1
	ret
END_ASM_FUNC(cpu_get_id)

DECL_ASM_FUNC(arch_spin_trylock)
	mov x2, x0
	mov x1, #1
	ldaxr x0, [x2]
	cbnz x0, 1f
	stxr w0, x1, [x2]
1:	ret
END_ASM_FUNC(arch_spin_trylock)

DECL_ASM_FUNC(arch_spin_lock)
	mov x1, #1
	adrp x3, panic_stop
	add x3, x3, #:lo12:panic_stop
	sevl
1:	wfe
2:	ldarb w4, [x3]
	cbnz w4, cpu_freeze
	ldaxr x2, [x0]
	cbnz x2, 1b
	stxr w2, x1, [x0]
	/* A failed store clears the exclusive monitor. Retry immediately: an
	 * unlocked word has no remaining owner to send a wakeup event. */
	cbnz w2, 2b
	ret
END_ASM_FUNC(arch_spin_lock)

DECL_ASM_FUNC(arch_spin_unlock)
	stlr xzr, [x0]
	ret
END_ASM_FUNC(arch_spin_unlock)
