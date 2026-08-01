#include<asm.h>
#include<kernel/asm.h>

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
1:	ldrex r2, [r0]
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
