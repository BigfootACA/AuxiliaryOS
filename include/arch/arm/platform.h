/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ARM registers read/write declaration
 *
 */

#ifndef _ARM_PLATFORM_H
#define _ARM_PLATFORM_H
#define ARCH_ELF_MACHINE 40
extern void secondary_cpu_entry(void);
extern void arm_enable_async_abort(void);
extern void arm_disable_async_abort(void);
extern void arm_enable_interrupts(void);
extern void arm_disable_interrupts(void);
extern void arm_enable_irq(void);
extern void arm_disable_irq(void);
extern void arm_enable_fiq(void);
extern void arm_disable_fiq(void);
extern void arm_enable_exceptions(void);
extern void arm_disable_exceptions(void);
extern void arm_enable_vfp(void);
extern void arm_data_mem_barrier(void);
extern void arm_data_sync_barrier(void);
extern void arm_ins_sync_barrier(void);
#if defined(HAVE_uintn_t)
extern uintn_t arm_read_daif(void);
extern void arm_write_daif(uintn_t value);
extern uintn_t arm_read_tpidr_kernel(void);
extern void arm_write_tpidr_kernel(uintn_t value);
extern uintn_t arm_read_tpidr(void);
extern void arm_write_tpidr(uintn_t value);
extern uintn_t arm_read_cache_info(void);
extern uint32_t arm_read_sctlr(void);
extern void arm_write_sctlr(uint32_t value);
extern uint32_t arm_read_ttbcr(void);
extern void arm_write_ttbcr(uint32_t value);
extern uint64_t arm_read_ttbr0(void);
extern void arm_write_ttbr0(uint64_t value);
extern uint64_t arm_read_ttbr1(void);
extern void arm_write_ttbr1(uint64_t value);
extern uint32_t arm_read_mair0(void);
extern void arm_write_mair0(uint32_t value);
extern uint32_t arm_read_mair1(void);
extern void arm_write_mair1(uint32_t value);
extern uint32_t arm_read_id_mmfr0(void);
extern uint32_t arm_read_cntfrq(void);
extern uint64_t arm_read_cntpct(void);
extern uint32_t arm_read_cntv_tval(void);
extern uint32_t arm_read_cntv_ctl(void);
extern void arm_write_cntv_tval(uint32_t value);
extern void arm_write_cntv_ctl(uint32_t value);
extern void arm_inv_data_cache_by_mva(uintn_t value);
extern void arm_clean_data_cache_by_mva(uintn_t value);
extern void arm_clean_data_cache_to_pou_by_mva(uintn_t value);
extern void arm_clean_inv_data_cache_by_mva(uintn_t value);
extern void arm_inv_ins_cache_to_pou_by_mva(uintn_t value);
extern void arm_inv_tlb_el1(void);
extern void arm_inv_tlb_page_el1(uintn_t value);
extern void arm_inv_tlb_asid_el1(uintn_t value);
#endif

#if defined(header_func)&&defined(force_inline)
header_func force_inline void cpu_wait(void){asm volatile("wfe");}
header_func force_inline void cpu_wait_interrupt(void){
	asm volatile("wfi":::"memory");
}
header_func force_inline void cpu_send(void){asm volatile("sev");}
header_func force_inline void cpu_relax(void){asm volatile("yield");}
header_func force_inline void mem_barrier(void){
	asm volatile("dmb ish":::"memory");
	asm volatile("dsb ish":::"memory");
	asm volatile("isb":::"memory");
}
#if defined(HAVE_uintn_t)
header_func force_inline int arm_is_enabled_mmu(void){
	return (arm_read_sctlr()&1U)!=0;
}
header_func uintn_t arm_data_cache_line_length(void){
	return 4U<<((arm_read_cache_info()>>16)&0xf);
}
header_func uintn_t arm_ins_cache_line_length(void){
	return 4U<<(arm_read_cache_info()&0xf);
}
#endif
#endif
#endif
