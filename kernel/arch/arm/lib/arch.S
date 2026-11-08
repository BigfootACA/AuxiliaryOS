#include<asm.h>
#include<kernel/core/asm.h>

.fpu vfpv4

DECL_ASM_FUNC(cpu_relax)
	yield
	bx lr
END_ASM_FUNC(cpu_relax)

DECL_ASM_FUNC(cpu_freeze)
	cpsid if
	wfi
	b cpu_freeze
END_ASM_FUNC(cpu_freeze)

DECL_ASM_FUNC(arm_enable_async_abort)
	cpsie a
	isb
	bx lr
END_ASM_FUNC(arm_enable_async_abort)

DECL_ASM_FUNC(arm_disable_async_abort)
	cpsid a
	isb
	bx lr
END_ASM_FUNC(arm_disable_async_abort)

DECL_ASM_FUNC(arm_enable_interrupts)
	cpsie if
	isb
	bx lr
END_ASM_FUNC(arm_enable_interrupts)

DECL_ASM_FUNC(arm_disable_interrupts)
	cpsid if
	isb
	bx lr
END_ASM_FUNC(arm_disable_interrupts)

DECL_ASM_FUNC(arm_enable_irq)
	cpsie i
	isb
	bx lr
END_ASM_FUNC(arm_enable_irq)

DECL_ASM_FUNC(arm_disable_irq)
	cpsid i
	isb
	bx lr
END_ASM_FUNC(arm_disable_irq)

DECL_ASM_FUNC(arm_enable_fiq)
	cpsie f
	isb
	bx lr
END_ASM_FUNC(arm_enable_fiq)

DECL_ASM_FUNC(arm_disable_fiq)
	cpsid f
	isb
	bx lr
END_ASM_FUNC(arm_disable_fiq)

DECL_ASM_FUNC(arm_enable_exceptions)
	cpsie aif
	isb
	bx lr
END_ASM_FUNC(arm_enable_exceptions)

DECL_ASM_FUNC(arm_disable_exceptions)
	cpsid aif
	isb
	bx lr
END_ASM_FUNC(arm_disable_exceptions)

DECL_ASM_FUNC(arm_read_daif)
	mrs r0, cpsr
	bx lr
END_ASM_FUNC(arm_read_daif)

DECL_ASM_FUNC(arm_write_daif)
	msr cpsr_c, r0
	isb
	bx lr
END_ASM_FUNC(arm_write_daif)

/* TPIDRPRW is privileged and remains local to the physical CPU. */
DECL_ASM_FUNC(arm_read_tpidr_kernel)
	mrc p15, 0, r0, c13, c0, 4
	isb
	bx lr
END_ASM_FUNC(arm_read_tpidr_kernel)

DECL_ASM_FUNC(arm_write_tpidr_kernel)
	mcr p15, 0, r0, c13, c0, 4
	isb
	bx lr
END_ASM_FUNC(arm_write_tpidr_kernel)

/* TPIDRURW is the Linux userspace thread pointer register. */
DECL_ASM_FUNC(arm_read_tpidr)
	mrc p15, 0, r0, c13, c0, 2
	isb
	bx lr
END_ASM_FUNC(arm_read_tpidr)

DECL_ASM_FUNC(arm_write_tpidr)
	mcr p15, 0, r0, c13, c0, 2
	isb
	bx lr
END_ASM_FUNC(arm_write_tpidr)

DECL_ASM_FUNC(arm_enable_vfp)
	mrc p15, 0, r0, c1, c0, 2
	orr r0, r0, #(0xf << 20)
	mcr p15, 0, r0, c1, c0, 2
	isb
	vmrs r0, fpexc
	orr r0, r0, #(1 << 30)
	vmsr fpexc, r0
	bx lr
END_ASM_FUNC(arm_enable_vfp)

DECL_ASM_FUNC(arm_data_mem_barrier)
	dmb ish
	bx lr
END_ASM_FUNC(arm_data_mem_barrier)

DECL_ASM_FUNC(arm_data_sync_barrier)
	dsb ish
	bx lr
END_ASM_FUNC(arm_data_sync_barrier)

DECL_ASM_FUNC(arm_ins_sync_barrier)
	isb
	bx lr
END_ASM_FUNC(arm_ins_sync_barrier)

DECL_ASM_FUNC(arm_read_cache_info)
	mrc p15, 0, r0, c0, c0, 1
	bx lr
END_ASM_FUNC(arm_read_cache_info)

DECL_ASM_FUNC(arm_read_sctlr)
	mrc p15, 0, r0, c1, c0, 0
	bx lr
END_ASM_FUNC(arm_read_sctlr)

DECL_ASM_FUNC(arm_write_sctlr)
	mcr p15, 0, r0, c1, c0, 0
	isb
	bx lr
END_ASM_FUNC(arm_write_sctlr)

DECL_ASM_FUNC(arm_read_ttbcr)
	mrc p15, 0, r0, c2, c0, 2
	bx lr
END_ASM_FUNC(arm_read_ttbcr)

DECL_ASM_FUNC(arm_write_ttbcr)
	mcr p15, 0, r0, c2, c0, 2
	isb
	bx lr
END_ASM_FUNC(arm_write_ttbcr)

DECL_ASM_FUNC(arm_read_ttbr0)
	mrrc p15, 0, r0, r1, c2
	bx lr
END_ASM_FUNC(arm_read_ttbr0)

DECL_ASM_FUNC(arm_write_ttbr0)
	mcrr p15, 0, r0, r1, c2
	isb
	bx lr
END_ASM_FUNC(arm_write_ttbr0)

DECL_ASM_FUNC(arm_read_ttbr1)
	mrrc p15, 1, r0, r1, c2
	bx lr
END_ASM_FUNC(arm_read_ttbr1)

DECL_ASM_FUNC(arm_write_ttbr1)
	mcrr p15, 1, r0, r1, c2
	isb
	bx lr
END_ASM_FUNC(arm_write_ttbr1)

DECL_ASM_FUNC(arm_read_mair0)
	mrc p15, 0, r0, c10, c2, 0
	bx lr
END_ASM_FUNC(arm_read_mair0)

DECL_ASM_FUNC(arm_write_mair0)
	mcr p15, 0, r0, c10, c2, 0
	isb
	bx lr
END_ASM_FUNC(arm_write_mair0)

DECL_ASM_FUNC(arm_read_mair1)
	mrc p15, 0, r0, c10, c2, 1
	bx lr
END_ASM_FUNC(arm_read_mair1)

DECL_ASM_FUNC(arm_write_mair1)
	mcr p15, 0, r0, c10, c2, 1
	isb
	bx lr
END_ASM_FUNC(arm_write_mair1)

DECL_ASM_FUNC(arm_read_id_mmfr0)
	mrc p15, 0, r0, c0, c1, 4
	bx lr
END_ASM_FUNC(arm_read_id_mmfr0)

DECL_ASM_FUNC(arm_read_cntfrq)
	mrc p15, 0, r0, c14, c0, 0
	bx lr
END_ASM_FUNC(arm_read_cntfrq)

DECL_ASM_FUNC(arm_read_cntpct)
	mrrc p15, 0, r0, r1, c14
	bx lr
END_ASM_FUNC(arm_read_cntpct)

DECL_ASM_FUNC(arm_read_cntv_tval)
	mrc p15, 0, r0, c14, c3, 0
	bx lr
END_ASM_FUNC(arm_read_cntv_tval)

DECL_ASM_FUNC(arm_write_cntv_tval)
	mcr p15, 0, r0, c14, c3, 0
	isb
	bx lr
END_ASM_FUNC(arm_write_cntv_tval)

DECL_ASM_FUNC(arm_read_cntv_ctl)
	mrc p15, 0, r0, c14, c3, 1
	bx lr
END_ASM_FUNC(arm_read_cntv_ctl)

DECL_ASM_FUNC(arm_write_cntv_ctl)
	mcr p15, 0, r0, c14, c3, 1
	isb
	bx lr
END_ASM_FUNC(arm_write_cntv_ctl)

DECL_ASM_FUNC(arm_inv_data_cache_by_mva)
	mcr p15, 0, r0, c7, c6, 1
	bx lr
END_ASM_FUNC(arm_inv_data_cache_by_mva)

DECL_ASM_FUNC(arm_clean_data_cache_by_mva)
	mcr p15, 0, r0, c7, c10, 1
	bx lr
END_ASM_FUNC(arm_clean_data_cache_by_mva)

DECL_ASM_FUNC(arm_clean_data_cache_to_pou_by_mva)
	mcr p15, 0, r0, c7, c11, 1
	bx lr
END_ASM_FUNC(arm_clean_data_cache_to_pou_by_mva)

DECL_ASM_FUNC(arm_clean_inv_data_cache_by_mva)
	mcr p15, 0, r0, c7, c14, 1
	bx lr
END_ASM_FUNC(arm_clean_inv_data_cache_by_mva)

DECL_ASM_FUNC(arm_inv_ins_cache_to_pou_by_mva)
	mcr p15, 0, r0, c7, c5, 1
	bx lr
END_ASM_FUNC(arm_inv_ins_cache_to_pou_by_mva)

DECL_ASM_FUNC(arm_inv_tlb_el1)
	dsb ishst
	mov r0, #0
	mcr p15, 0, r0, c8, c3, 0
	dsb ish
	isb
	bx lr
END_ASM_FUNC(arm_inv_tlb_el1)

DECL_ASM_FUNC(arm_inv_tlb_page_el1)
	lsr r0, r0, #12
	lsl r0, r0, #12
	dsb ishst
	mcr p15, 0, r0, c8, c3, 3
	dsb ish
	isb
	bx lr
END_ASM_FUNC(arm_inv_tlb_page_el1)

DECL_ASM_FUNC(arm_inv_tlb_asid_el1)
	and r0, r0, #0xff
	dsb ishst
	mcr p15, 0, r0, c8, c3, 2
	dsb ish
	isb
	bx lr
END_ASM_FUNC(arm_inv_tlb_asid_el1)

DECL_ASM_FUNC(cpu_enable_interrupt)
	b arm_enable_interrupts
END_ASM_FUNC(cpu_enable_interrupt)

DECL_ASM_FUNC(cpu_disable_interrupt)
	b arm_disable_interrupts
END_ASM_FUNC(cpu_disable_interrupt)

DECL_ASM_FUNC(cpu_get_number)
	mrc p15, 0, r0, c0, c0, 5
	bic r0, r0, #0xff000000
	bx lr
END_ASM_FUNC(cpu_get_number)

DECL_ASM_FUNC(cpu_get_id)
	mrc p15, 0, r0, c0, c0, 0
	bx lr
END_ASM_FUNC(cpu_get_id)

DECL_ASM_FUNC(arch_spin_trylock)
	mov r1, r0
	ldrex r2, [r1]
	cmp r2, #0
	bne 1f
	mov r2, #1
	strex r0, r2, [r1]
	dmb ish
	bx lr
1:	clrex
	mov r0, r2
	bx lr
END_ASM_FUNC(arch_spin_trylock)

DECL_ASM_FUNC(arch_spin_lock)
	mov r1, #1
	ldr r3, =panic_stop
1:	ldrb r12, [r3]
	cmp r12, #0
	bne cpu_freeze
	ldrex r2, [r0]
	cmp r2, #0
	wfene
	bne 1b
	strex r2, r1, [r0]
	cmp r2, #0
	bne 1b
	dmb ish
	bx lr
END_ASM_FUNC(arch_spin_lock)

DECL_ASM_FUNC(arch_spin_unlock)
	mov r1, #0
	dmb ish
	str r1, [r0]
	sev
	bx lr
END_ASM_FUNC(arch_spin_unlock)
