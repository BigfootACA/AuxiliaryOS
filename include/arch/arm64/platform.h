/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ARM64 registers read/write declaration
 *
 */

#ifndef _AARCH64_PLATFORM_H
#define _AARCH64_PLATFORM_H
#define ARCH_ELF_MACHINE 183
/* Every root shares the tables of the vmalloc window, so anything may be there. */
#define ARCH_VMAP_SHARED 1
extern int arm64_host_is_vhe(void);
extern void secondary_cpu_entry(void);
extern void arm_enable_async_abort(void);
extern void arm_disable_async_abort(void);
extern void arm_enable_interrupts(void);
extern void arm_disable_interrupts(void);
extern void arm_enable_fiq(void);
extern void arm_disable_fiq(void);
extern void arm_enable_exceptions(void);
extern void arm_disable_exceptions(void);
extern void arm_enable_vfp(void);
extern void arm_data_mem_barrier(void);
extern void arm_data_sync_barrier(void);
extern void arm_ins_sync_barrier(void);
extern void arm_inv_tlb_local_el1(void);
#if defined(HAVE_uintn_t)
extern uintn_t arm_read_actlr(void);
extern uintn_t arm_read_cache_info(void);
#if defined(HAVE_bool)
extern bool arm_cache_type_note(void);
#endif
extern void arm_cache_user_init(void);
extern uint64_t arm_cache_type_user(void);
extern void arm_hwcap_note(void);
extern uint64_t arm_hwcap(void);
extern uint64_t arm_hwcap2(void);
extern uintn_t arm_read_cnt_hctl(void);
extern uintn_t arm_read_cpacr(void);
extern uintn_t arm_read_hcr(void);
extern uintn_t arm_read_midr(void);
extern uintn_t arm_read_mpidr(void);
extern uintn_t arm_read_tpidr(void);
extern uintn_t arm_read_vbar(void);
extern uintn_t arm_read_cntfrq(void);
extern uintn_t arm_read_cntpct(void);
extern uintn_t arm_read_cntkctl(void);
extern void arm64_register_policy(void);
extern uintn_t arm_read_cntp_tval(void);
extern uintn_t arm_read_cntp_ctl(void);
extern uintn_t arm_read_cntv_tval(void);
extern uintn_t arm_read_cntv_ctl(void);
extern uintn_t arm_read_cntvct(void);
extern uintn_t arm_read_cntp_cval(void);
extern uintn_t arm_read_cntv_cval(void);
extern uintn_t arm_read_cntvoff(void);
extern void arm_write_actlr(uintn_t);
extern void arm_write_cnt_hctl(uintn_t);
extern void arm_write_cpacr(uintn_t);
extern void arm_write_hcr(uintn_t);
extern void arm_write_tpidr(uintn_t);
extern void arm_write_vbar(uintn_t);
extern void arm_write_cntfrq(uintn_t);
extern void arm_write_cntkctl(uintn_t);
extern void arm_write_cntp_tval(uintn_t);
extern void arm_write_cntp_ctl(uintn_t);
extern void arm_write_cntv_tval(uintn_t);
extern void arm_write_cntv_ctl(uintn_t);
extern void arm_write_cntp_cval(uintn_t);
extern void arm_write_cntv_cval(uintn_t);
extern void arm_write_cntvoff(uintn_t);
extern void arm_inv_data_cache_by_mva(uintn_t val);
extern void arm_clean_data_cache_by_mva(uintn_t val);
/*
 * Invalidate one page, or one address space, of the EL1 regime across the
 * inner shareable domain. The fault path uses the per page form: flushing the
 * whole TLB for every page it populates would be ruinous.
 */
extern void arm_inv_tlb_page_el1(uintn_t virt);
extern void arm_inv_tlb_asid_el1(uintn_t asid);
extern void arm_clean_data_cache_to_pou_by_mva(uintn_t val);
extern void arm_clean_inv_data_cache_by_mva(uintn_t val);
extern void arm_inv_ins_cache_to_pou_by_mva(uintn_t val);
#endif
#if defined(header_func)
#if defined(HAVE_uintn_t)
/*
 * PSTATE.DAIF and TPIDR_EL1 are read and written without an ISB: writing the
 * one takes effect for what follows, and this PE reads back what it wrote to
 * the other. Every lock and interrupt mask goes through these. "memory" keeps
 * accesses inside the section a mask delimits, and volatile keeps a CPU
 * pointer from being reused across a point where the task may have moved.
 */
header_func force_inline uintn_t arm_read_daif(void){
	uintn_t value;
	asm volatile("mrs %0, daif":"=r"(value));
	return value;
}
header_func force_inline void arm_write_daif(uintn_t value){asm volatile("msr daif, %0"::"r"(value):"memory");}
header_func force_inline void arm_enable_irq(void){asm volatile("msr daifclr, #2":::"memory");}
header_func force_inline void arm_disable_irq(void){asm volatile("msr daifset, #2":::"memory");}
header_func force_inline uintn_t arm_read_tpidr_kernel(void){
	uintn_t value;
	asm volatile("mrs %0, tpidr_el1":"=r"(value));
	return value;
}
header_func force_inline void arm_write_tpidr_kernel(uintn_t value){
	asm volatile("msr tpidr_el1, %0"::"r"(value):"memory");
}
header_func uintn_t arm_data_cache_line_length(void){return 4<<((arm_read_cache_info()>>16)&0xf);}
header_func uintn_t arm_ins_cache_line_length(void){return 4<<(arm_read_cache_info()&0xf);}
#endif
#endif
#define FUNC_RD_SYSREG(_reg,_type)\
	header_func force_inline _type arm_read_##_reg(void){\
		register uintn_t val;\
		asm volatile("mrs %0, "#_reg:"=r"(val));\
		return (_type)val;\
	}
#define FUNC_WR_SYSREG(_reg,_type)\
	header_func force_inline _type arm_write_##_reg(register _type val){\
		asm volatile("msr "#_reg", %0"::"r"(val.value));\
		asm volatile("isb");\
		return val;\
	}
#define FUNC_RW_SYSREG(_reg,_type)\
	FUNC_RD_SYSREG(_reg,_type)\
	FUNC_WR_SYSREG(_reg,_type)
#define FUNC_WR_ELX_SYSREG(_reg,_type) \
	header_func force_inline _type arm_write_##_reg##_elx(register _type val){\
		switch(arm_read_current_el().EL){\
			case CURR_EL3:arm_write_##_reg##_el3(val);\
			case CURR_EL2:arm_write_##_reg##_el2(val);\
			case CURR_EL1:arm_write_##_reg##_el1(val);\
			default:return val;\
		}\
	}
#define FUNC_WR_ELXS_SYSREG(_reg,_type)\
	FUNC_WR_SYSREG(_reg##_el1,_type)\
	FUNC_WR_SYSREG(_reg##_el2,_type)\
	FUNC_WR_SYSREG(_reg##_el3,_type)\
	FUNC_WR_ELX_SYSREG(_reg,_type)
#define FUNC_WR_ELS_SYSREG(_reg,_type) \
	header_func force_inline _type arm_write_##_reg(register _type val){\
		switch(arm_read_current_el().EL){\
			case CURR_EL3:return arm_write_##_reg##_el3(val);\
			case CURR_EL2:return arm_write_##_reg##_el2(val);\
			case CURR_EL1:return arm_write_##_reg##_el1(val);\
			default:return val;\
		}\
	}
#define FUNC_WR_ELSS_SYSREG(_reg,_type)\
	FUNC_WR_SYSREG(_reg##_el1,_type)\
	FUNC_WR_SYSREG(_reg##_el2,_type)\
	FUNC_WR_SYSREG(_reg##_el3,_type)\
	FUNC_WR_ELS_SYSREG(_reg,_type)\
	FUNC_WR_ELX_SYSREG(_reg,_type)
#define FUNC_ELS(_name,_type,_def)\
	header_func force_inline _type arm_##_name(void){\
		switch(arm_read_current_el().EL){\
			case CURR_EL3:return arm_##_name##_el3();\
			case CURR_EL2:return arm_##_name##_el2();\
			case CURR_EL1:return arm_##_name##_el1();\
			default:return _def;\
		}\
	}
#define FUNC_ELS_VOID(_name)\
	header_func force_inline void arm_##_name(void){\
		switch(arm_read_current_el().EL){\
			case CURR_EL3:arm_##_name##_el3();break;\
			case CURR_EL2:arm_##_name##_el2();break;\
			case CURR_EL1:arm_##_name##_el1();break;\
			default:;\
		}\
	}
#define FUNC_RD_ELS_SYSREG(_reg,_type)\
	FUNC_ELS(read_##_reg,_type,(_type){.value=0})
#define FUNC_RD_ELSS_SYSREG(_reg,_type)\
	FUNC_RD_SYSREG(_reg##_el1,_type)\
	FUNC_RD_SYSREG(_reg##_el2,_type)\
	FUNC_RD_SYSREG(_reg##_el3,_type)\
	FUNC_RD_ELS_SYSREG(_reg,_type)
#define FUNC_RW_ELSS_SYSREG(_reg,_type)\
	FUNC_RD_ELSS_SYSREG(_reg,_type)\
	FUNC_WR_ELSS_SYSREG(_reg,_type)
#define FUNC_RW_ELS_SYSREG(_reg,_type)\
	FUNC_RD_ELS_SYSREG(_reg,_type)\
	FUNC_WR_ELS_SYSREG(_reg,_type)

#if defined(header_func)&&defined(force_inline)
header_func force_inline void cpu_wait(void){asm volatile("wfe":::"memory");}
header_func force_inline void cpu_wait_interrupt(void){
	asm volatile("wfi":::"memory");
}
header_func force_inline void cpu_send(void){asm volatile("sev":::"memory");}
header_func force_inline void cpu_relax(void){asm volatile("yield":::"memory");}
header_func force_inline void mem_barrier(void){
	asm volatile("dmb sy":::"memory");
	asm volatile("dsb sy":::"memory");
	asm volatile("isb":::"memory");
}
#endif
#endif
