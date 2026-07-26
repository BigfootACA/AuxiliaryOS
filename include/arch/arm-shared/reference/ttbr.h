/*
 *
 * Copyright (C) 2013-2023 Arm Limited or its affiliates. All rights reserved.
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * From Arm(C) Architecture Reference Manual for A-profile architecture
 * ARM DDI 0487J.a ID042523
 *
 */

#ifndef _ARM_REFERENCE_TTBR_H
#define _ARM_REFERENCE_TTBR_H
#ifndef _ASM_FILE
typedef union ttbr_data ttbr_data;

#if \
	defined(HAVE_bool)&&\
	defined(HAVE_uint64_t)&&\
	defined(HAVE_uint32_t)&&\
	defined(HAVE_uint16_t)&&\
	defined(HAVE_uint8_t)&&\
	defined(cdecl_attr_packed)
/*
 * D19.2.152 TTBR0_EL1, Translation Table Base Register 0 (EL1)
 * The TTBR0_EL1 characteristics are:
 * Purpose
 *     Holds the base address of the translation table for the initial lookup for stage 1 of the translation of
 *     an address from the lower VA range in the EL1&0 translation regime, and other information for this
 *     translation regime.
 * Configurations
 *     AArch64 System register TTBR0_EL1 bits [63:0] are architecturally mapped to AArch32 System register TTBR0[63:0].
 * Attributes
 *     TTBR0_EL1 is a 64-bit register.
 *
 * Include: TTBR0_EL1, TTBR0_EL2, TTBR0_EL3, TTBR1_EL1, TTBR1_EL2, TTBR1_EL3
 */
union ttbr_data{
	struct{
		/*
		 * CnP, bit [0]
		 *     When FEAT_TTCNP is implemented:
		 *         Common not Private. This bit indicates whether each entry that is pointed to by TTBR0_EL1
		 *         is a member of a common set that can be used by every PE in the Inner Shareable domain
		 *         for which the value of TTBR0_EL1.CnP is 1.
		 *         0b0 The translation table entries pointed to by TTBR0_EL1, for the current translation
		 *             regime and ASID, are permitted to differ from corresponding entries for TTBR0_EL1 for
		 *             other PEs in the Inner Shareable domain. This is not affected by:
		 *             - The value of TTBR0_EL1.CnP on those other PEs.
		 *             - The value of the current ASID.
		 *             - If EL2 is implemented and enabled in the current Security state, the value of the
		 *               current VMID.
		 *         0b1 The translation table entries pointed to by TTBR0_EL1 are the same as the translation
		 *             table entries for every other PE in the Inner Shareable domain for which the value of
		 *             TTBR0_EL1.CnP is 1 and all of the following apply:
		 *             - The translation table entries are pointed to by TTBR0_EL1.
		 *             - The translation tables relate to the same translation regime.
		 *             - The ASID is the same as the current ASID.
		 *             - If EL2 is implemented and enabled in the current Security state, the value of the
		 *               current VMID.
		 *         This bit is permitted to be cached in a TLB.
		 *         When a TLB combines entries from stage 1 translation and stage 2 translation into a
		 *         single entry, that entry can only be shared between different PEs if the value of the CnP
		 *         bit is 1 for both stage 1 and stage 2.
		 *         ----Note----
		 *         If the value of the TTBR0_EL1.CnP bit is 1 on multiple PEs in the same Inner Shareable
		 *         domain and those TTBR0_EL1s do not point to the same translation table entries when the
		 *         other conditions specified for the case when the value of CnP is 1 apply, then the
		 *         results of translations are CONSTRAINED UNPREDICTABLE, see CONSTRAINED UNPREDICTABLE
		 *         behaviors due to caching of control or data values on page K1-12573.
		 *         The reset behavior of this field is:
		 *         - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 *     Otherwise:
		 *         Reserved, RES0.
		 */
		bool CnP:1;
		/*
		 * BADDR[47:1], bits [47:1]
		 *     Translation table base address:
		 *     - Bits A[47:x] of the stage 1 translation table base address bits are in register bits[47:x].
		 *     - Bits A[(x-1):0] of the stage 1 translation table base address are zero.
		 *     Address bit x is the minimum address bit required to align the translation table to the size of
		 *     the table. The AArch64 Virtual Memory System Architecture chapter describes how x is calculated
		 *     based on the value of TCR_EL1.T0SZ, the translation stage, and the translation granule size.
		 *     ----Note----
		 *     If an OA size of more than 48 bits is in use, and the translation table has fewer than eight
		 *     entries, the table must be aligned to 64 bytes. Otherwise the translation table must be aligned
		 *     to the size of the table.
		 *     ------------
		 *     If the value of TCR_EL1.IPS is not 0b110, then:
		 *     - Register bits[(x-1):1] are RES0.
		 *     - If the implementation supports 52-bit PAs and IPAs, then bits A[51:48] of the stage 1
		 *     translation table base address are 0b0000.
		 *     If FEAT_LPA is implemented and the value of TCR_EL1.IPS is 0b110, then:
		 *     - Bits A[51:48] of the stage 1 translation table base address bits are in register bits[5:2].
		 *     - Register bit[1] is RES0.
		 *     - The smallest permitted value of x is 6.
		 *     - When x>6, register bits[(x-1):6] are RES0.
		 *     ----Note----
		 *     TCR_EL1.IPS==0b110 is permitted when:
		 *     - FEAT_LPA is implemented and the 64KB translation granule is used.
		 *     - FEAT_LPA2 is implemented and the 4KB or 16KB translation granule is used.
		 *     When the value of ID_AA64MMFR0_EL1.PARange indicates that the implementation does not support a
		 *     52 bit PA size, if a translation table lookup uses this register when the Effective value of
		 *     TCR_EL1.IPS is 0b110 and the value of register bits[5:2] is nonzero, an Address size fault is
		 *     generated.
		 *     ------------
		 *     If any register bit[47:1] that is defined as RES0 has the value 1 when a translation table walk
		 *     is done using TTBR0_EL1, then the translation table base address might be misaligned, with
		 *     effects that are CONSTRAINED UNPREDICTABLE, and must be one of the following:
		 *     - Bits A[(x-1):0] of the stage 1 translation table base address are treated as if all the bits
		 *     are zero. The value read back from the corresponding register bits is either the value written to
		 *     the register or zero.
		 *     - The result of the calculation of an address for a translation table walk using this register
		 *     can be corrupted in those bits that are nonzero.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		uint64_t BADDR:47;
		/*
		 * ASID, bits [63:48]
		 *     An ASID for the translation table base address. The TCR_EL1.A1 field selects either
		 *     TTBR0_EL1.ASID or TTBR1_EL1.ASID.
		 *     If the implementation has only 8 bits of ASID, then the upper 8 bits of this field are RES0.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		uint16_t ASID:16;
	}cdecl_attr_packed;
	#if defined(HAVE_mmu_table)
	mmu_table*table;
	#endif
	uint64_t value;
	void*pointer;
};
#if defined(static_assert)
static_assert(sizeof(ttbr_data)==sizeof(uint64_t),"ttbr_data size mismatch");
#endif
#define HAVE_ttbr_data
#endif
#if defined(HAVE_ttbr_data)&&defined(header_func)
FUNC_RW_ELSS_SYSREG(ttbr0,ttbr_data)
FUNC_RW_ELSS_SYSREG(ttbr1,ttbr_data)
#if \
	defined(HAVE_bool)&&\
	defined(HAVE_mmu_table)&&\
	defined(HAVE_mm_virt_to_phys)&&\
	defined(HAVE_mm_phys_to_virt)
#define DECL_SET_MMU_TABLE(_type)\
	header_func force_inline bool arm_set_mmu_table##_type(mmu_table*tbl){\
		ttbr_data ttbr={.value=0};\
		if(tbl){\
			uintn_t addr=mm_virt_to_phys((uintn_t)tbl);\
			if(addr==0||addr==UINTN_MAX)return false;\
			ttbr.BADDR=addr>>1;\
		}\
		arm_write_ttbr##_type(ttbr);\
		return true;\
	}
#define DECL_GET_MMU_TABLE(_type)\
	header_func force_inline mmu_table*arm_get_mmu_table##_type(void){\
		ttbr_data ttbr=arm_read_ttbr##_type();\
		if(ttbr.value==0)return NULL;\
		mmu_table*tbl=(void*)mm_phys_to_virt(ttbr.BADDR<<1);\
		if(tbl==(void*)UINTN_MAX)tbl=NULL;\
		return tbl;\
	}
#define DECL_WRAPPER(_ret,_name,_el,_decl,_arg,_def)\
	header_func force_inline _ret _name##_el _decl{\
		switch(tbl){\
			case 0:return _name##0##_el _arg;\
			case 1:return _name##1##_el _arg;\
			default:return _def;\
		}\
	}
#define DECL_GET_MMU_TABLE_WRAP(_type) DECL_WRAPPER(mmu_table*,arm_get_mmu_table,_type,(uint8_t tbl),(),NULL)
#define DECL_SET_MMU_TABLE_WRAP(_type) DECL_WRAPPER(bool,arm_set_mmu_table,_type,(uint8_t tbl,mmu_table*table),(table),false)
#define DECL_MMU_TABLE(_type)\
	DECL_SET_MMU_TABLE(_type)\
	DECL_GET_MMU_TABLE(_type)
#define DECL_MMU_TABLE_WRAP(_type)\
	DECL_SET_MMU_TABLE_WRAP(_type)\
	DECL_GET_MMU_TABLE_WRAP(_type)\
	DECL_WRAPPER(ttbr_data,arm_read_ttbr,_type,(uint8_t tbl),(),(ttbr_data){.value=0})\
	DECL_WRAPPER(ttbr_data,arm_write_ttbr,_type,(uint8_t tbl,ttbr_data ttbr),(ttbr),(ttbr_data){.value=0})
#define DECL_MMU_TABLEX(_type)\
	DECL_MMU_TABLE(_type)\
	DECL_MMU_TABLE(_type##_el1)\
	DECL_MMU_TABLE(_type##_el2)\
	DECL_MMU_TABLE(_type##_el3)\
	DECL_SET_MMU_TABLE(_type##_elx)
DECL_MMU_TABLEX(0)
DECL_MMU_TABLEX(1)
DECL_MMU_TABLE_WRAP()
DECL_MMU_TABLE_WRAP(_el1)
DECL_MMU_TABLE_WRAP(_el2)
DECL_MMU_TABLE_WRAP(_el3)
DECL_SET_MMU_TABLE_WRAP(_elx)
#undef DECL_SET_MMU_TABLE_WRAP
#undef DECL_GET_MMU_TABLE_WRAP
#undef DECL_MMU_TABLE_WRAP
#undef DECL_SET_MMU_TABLE
#undef DECL_GET_MMU_TABLE
#undef DECL_MMU_TABLEX
#undef DECL_MMU_TABLE
#undef DECL_WRAPPER
#endif
#endif
#endif
#endif
