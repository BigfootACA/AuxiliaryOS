/*
 *
 * Copyright (C) 2013-2023 Arm Limited or its affiliates. All rights reserved.
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * From Arm(C) Architecture Reference Manual for A-profile architecture
 * ARM DDI 0487J.a ID042523
 *
 */

#ifndef _ARM_REFERENCE_SCTLR_H
#define _ARM_REFERENCE_SCTLR_H
#ifndef _ASM_FILE
typedef union sctlr_data sctlr_data;

#if \
	defined(HAVE_bool)&&\
	defined(HAVE_uint8_t)&&\
	defined(HAVE_uint16_t)&&\
	defined(HAVE_uint32_t)&&\
	defined(HAVE_uint64_t)&&\
	defined(cdecl_attr_packed)
union sctlr_data{
	struct{
		bool M:1;
		bool A:1;
		bool C:1;
		bool SA:1;
		bool SA0:1;
		bool CP15BEN:1;
		bool nAA:1;
		bool ITD:1;
		bool SED:1;
		bool UMA:1;
		bool EnRCTX:1;
		bool EOS:1;
		bool I:1;
		bool EnDB:1;
		bool DZE:1;
		bool UCT:1;
		bool nTWI:1;
		bool RES0_1:1;
		bool nTWE:1;
		bool WXN:1;
		bool TSCXT:1;
		bool IESB:1;
		bool EIS:1;
		bool SPAN:1;
		bool E0E:1;
		bool EE:1;
		bool UCI:1;
		bool EnDA:1;
		bool nTLSMD:1;
		bool LSMAOE:1;
		bool EnIB:1;
		bool EnIA:1;
		bool CMOW:1;
		bool MSCEn:1;
		bool RES0_2:1;
		bool BT0:1;
		bool BT1:1;
		bool ITFSB:1;
		uint16_t TCF0:2;
		uint16_t TCF:2;
		bool ATA0:1;
		bool ATA:1;
		bool DSSBS:1;
		bool TWEDEn:1;
		uint16_t TWEDEL:4;
		bool TMT0:1;
		bool TMT:1;
		bool TME0:1;
		bool TME:1;
		bool EnASR:1;
		bool EnAS0:1;
		bool EnALS:1;
		bool EPAN:1;
		uint16_t RES0_3:2;
		bool EnTP2:1;
		bool NMI:1;
		bool SPINTMASK:1;
		bool TIDCP:1;
	}cdecl_attr_packed;
	uint64_t value;
}cdecl_attr_packed;
#define HAVE_sctlr_data
#endif
#if defined(header_func)&&defined(HAVE_uint8_t)
#if defined(HAVE_sctlr_data)
FUNC_RW_ELSS_SYSREG(sctlr,sctlr_data)
#define DECL_EL_EN(_name,_el,_i)\
	header_func force_inline void arm_enable_##_name##_##_el(void){\
		sctlr_data d=arm_read_sctlr_##_el();\
		d._i=true;\
		arm_write_sctlr_##_el(d);\
		mem_barrier();\
	}\
	header_func force_inline void arm_disable_##_name##_##_el(void){\
		sctlr_data d=arm_read_sctlr_##_el();\
		d._i=false;\
		arm_write_sctlr_##_el(d);\
		mem_barrier();\
	}

#define DECL_EL(_el,_tlbi)\
	header_func force_inline bool arm_is_enabled_mmu_##_el(void){\
		return arm_read_sctlr_##_el().M;\
	}\
	header_func force_inline void arm_inv_tlb_##_el(void){\
		/*
		 * The store that changed the descriptor has to be visible to
		 * the table walker before the invalidate, and the invalidate
		 * has to complete before the next translation. Without these
		 * barriers a stale entry can survive a page table update.
		 */\
		asm volatile("dsb ishst");\
		asm volatile("tlbi "#_tlbi);\
		asm volatile("dsb ish");\
		asm volatile("isb");\
	}\
	DECL_EL_EN(data_cache,_el,C)\
	DECL_EL_EN(ins_cache,_el,I)\
	DECL_EL_EN(align_check,_el,A)\
	DECL_EL_EN(stack_align_check,_el,SA)\
	DECL_EL_EN(stack_align0_check,_el,SA0)\
	header_func force_inline void arm_enable_mmu_##_el(void){\
		sctlr_data d=arm_read_sctlr_##_el();\
		arm_inv_tlb_##_el();\
		mem_barrier();\
		d.M=true;\
		arm_write_sctlr_##_el(d);\
		mem_barrier();\
	}\
	header_func force_inline void arm_enable_mmu_cache_##_el(void){\
		sctlr_data d=arm_read_sctlr_##_el();\
		arm_inv_tlb_##_el();\
		mem_barrier();\
		d.M=true,d.C=true,d.I=true;\
		arm_write_sctlr_##_el(d);\
		mem_barrier();\
	}\
	header_func force_inline void arm_disable_mmu_##_el(void){\
		sctlr_data d=arm_read_sctlr_##_el();\
		d.M=false;\
		arm_write_sctlr_##_el(d);\
		mem_barrier();\
	}\
	header_func force_inline void arm_disable_mmu_cache_##_el(void){\
		sctlr_data d=arm_read_sctlr_##_el();\
		d.M=false,d.C=false,d.I=false;\
		arm_write_sctlr_##_el(d);\
		mem_barrier();\
	}
DECL_EL(el1,vmalle1is)
DECL_EL(el2,alle2)
DECL_EL(el3,alle3)
FUNC_ELS(is_enabled_mmu,bool,false)
FUNC_ELS_VOID(inv_tlb)
FUNC_ELS_VOID(enable_mmu)
FUNC_ELS_VOID(disable_mmu)
FUNC_ELS_VOID(enable_mmu_cache)
FUNC_ELS_VOID(disable_mmu_cache)
FUNC_ELS_VOID(enable_data_cache)
FUNC_ELS_VOID(disable_data_cache)
FUNC_ELS_VOID(enable_ins_cache)
FUNC_ELS_VOID(disable_ins_cache)
FUNC_ELS_VOID(enable_align_check)
FUNC_ELS_VOID(disable_align_check)
FUNC_ELS_VOID(enable_stack_align_check)
FUNC_ELS_VOID(disable_stack_align_check)
FUNC_ELS_VOID(enable_stack_align0_check)
FUNC_ELS_VOID(disable_stack_align0_check)
#endif
#endif
#endif
#define SCTLR_M_BIT_OFF         0
#define SCTLR_M_BIT_LEN         1
#define SCTLR_A_BIT_OFF         1
#define SCTLR_A_BIT_LEN         1
#define SCTLR_C_BIT_OFF         2
#define SCTLR_C_BIT_LEN         1
#define SCTLR_SA_BIT_OFF        3
#define SCTLR_SA_BIT_LEN        1
#define SCTLR_SA0_BIT_OFF       4
#define SCTLR_SA0_BIT_LEN       1
#define SCTLR_CP15BEN_BIT_OFF   5
#define SCTLR_CP15BEN_BIT_LEN   1
#define SCTLR_nAA_BIT_OFF       6
#define SCTLR_nAA_BIT_LEN       1
#define SCTLR_ITD_BIT_OFF       7
#define SCTLR_ITD_BIT_LEN       1
#define SCTLR_SED_BIT_OFF       8
#define SCTLR_SED_BIT_LEN       1
#define SCTLR_UMA_BIT_OFF       9
#define SCTLR_UMA_BIT_LEN       1
#define SCTLR_EnRCTX_BIT_OFF    10
#define SCTLR_EnRCTX_BIT_LEN    1
#define SCTLR_EOS_BIT_OFF       11
#define SCTLR_EOS_BIT_LEN       1
#define SCTLR_I_BIT_OFF         12
#define SCTLR_I_BIT_LEN         1
#define SCTLR_EnDB_BIT_OFF      13
#define SCTLR_EnDB_BIT_LEN      1
#define SCTLR_DZE_BIT_OFF       14
#define SCTLR_DZE_BIT_LEN       1
#define SCTLR_UCT_BIT_OFF       15
#define SCTLR_UCT_BIT_LEN       1
#define SCTLR_nTWI_BIT_OFF      16
#define SCTLR_nTWI_BIT_LEN      1
#define SCTLR_nTWE_BIT_OFF      18
#define SCTLR_nTWE_BIT_LEN      1
#define SCTLR_WXN_BIT_OFF       19
#define SCTLR_WXN_BIT_LEN       1
#define SCTLR_TSCXT_BIT_OFF     20
#define SCTLR_TSCXT_BIT_LEN     1
#define SCTLR_IESB_BIT_OFF      21
#define SCTLR_IESB_BIT_LEN      1
#define SCTLR_EIS_BIT_OFF       22
#define SCTLR_EIS_BIT_LEN       1
#define SCTLR_SPAN_BIT_OFF      23
#define SCTLR_SPAN_BIT_LEN      1
#define SCTLR_E0E_BIT_OFF       24
#define SCTLR_E0E_BIT_LEN       1
#define SCTLR_EE_BIT_OFF        25
#define SCTLR_EE_BIT_LEN        1
#define SCTLR_UCI_BIT_OFF       26
#define SCTLR_UCI_BIT_LEN       1
#define SCTLR_EnDA_BIT_OFF      27
#define SCTLR_EnDA_BIT_LEN      1
#define SCTLR_nTLSMD_BIT_OFF    28
#define SCTLR_nTLSMD_BIT_LEN    1
#define SCTLR_LSMAOE_BIT_OFF    29
#define SCTLR_LSMAOE_BIT_LEN    1
#define SCTLR_EnIB_BIT_OFF      30
#define SCTLR_EnIB_BIT_LEN      1
#define SCTLR_EnIA_BIT_OFF      31
#define SCTLR_EnIA_BIT_LEN      1
#define SCTLR_CMOW_BIT_OFF      32
#define SCTLR_CMOW_BIT_LEN      1
#define SCTLR_MSCEn_BIT_OFF     33
#define SCTLR_MSCEn_BIT_LEN     1
#define SCTLR_BT0_BIT_OFF       35
#define SCTLR_BT0_BIT_LEN       1
#define SCTLR_BT1_BIT_OFF       36
#define SCTLR_BT1_BIT_LEN       1
#define SCTLR_ITFSB_BIT_OFF     37
#define SCTLR_ITFSB_BIT_LEN     1
#define SCTLR_TCF0_BIT_OFF      38
#define SCTLR_TCF0_BIT_LEN      2
#define SCTLR_TCF_BIT_OFF       40
#define SCTLR_TCF_BIT_LEN       2
#define SCTLR_ATA0_BIT_OFF      42
#define SCTLR_ATA0_BIT_LEN      1
#define SCTLR_ATA_BIT_OFF       43
#define SCTLR_ATA_BIT_LEN       1
#define SCTLR_DSSBS_BIT_OFF     44
#define SCTLR_DSSBS_BIT_LEN     1
#define SCTLR_TWEDEn_BIT_OFF    45
#define SCTLR_TWEDEn_BIT_LEN    1
#define SCTLR_TWEDEL_BIT_OFF    46
#define SCTLR_TWEDEL_BIT_LEN    4
#define SCTLR_TMT0_BIT_OFF      50
#define SCTLR_TMT0_BIT_LEN      1
#define SCTLR_TMT_BIT_OFF       51
#define SCTLR_TMT_BIT_LEN       1
#define SCTLR_TME0_BIT_OFF      52
#define SCTLR_TME0_BIT_LEN      1
#define SCTLR_TME_BIT_OFF       53
#define SCTLR_TME_BIT_LEN       1
#define SCTLR_EnASR_BIT_OFF     54
#define SCTLR_EnASR_BIT_LEN     1
#define SCTLR_EnAS0_BIT_OFF     55
#define SCTLR_EnAS0_BIT_LEN     1
#define SCTLR_EnALS_BIT_OFF     56
#define SCTLR_EnALS_BIT_LEN     1
#define SCTLR_EPAN_BIT_OFF      57
#define SCTLR_EPAN_BIT_LEN      1
#define SCTLR_EnTP2_BIT_OFF     60
#define SCTLR_EnTP2_BIT_LEN     1
#define SCTLR_NMI_BIT_OFF       61
#define SCTLR_NMI_BIT_LEN       1
#define SCTLR_SPINTMASK_BIT_OFF 62
#define SCTLR_SPINTMASK_BIT_LEN 1
#define SCTLR_TIDCP_BIT_OFF     63
#define SCTLR_TIDCP_BIT_LEN     1
#endif
