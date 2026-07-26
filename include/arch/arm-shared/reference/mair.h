/*
 *
 * Copyright (C) 2013-2023 Arm Limited or its affiliates. All rights reserved.
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * From Arm(C) Architecture Reference Manual for A-profile architecture
 * ARM DDI 0487J.a ID042523
 *
 */

#ifndef _ARM_REFERENCE_MAIR_H
#define _ARM_REFERENCE_MAIR_H
#ifndef _ASM_FILE
typedef union mair_data mair_data;
typedef union mair_attr_data mair_attr_data;
typedef enum mair_pa_range mair_pa_range;
typedef enum mair_attr_device mair_attr_device;

enum mair_attr_device{
	MAIR_ATTR_DEVICE_nGnRnE = 0,  // 0b00 Device-nGnRnE memory
	MAIR_ATTR_DEVICE_nGnRE  = 1,  // 0b01 Device-nGRE memory
	MAIR_ATTR_DEVICE_nGRE   = 2,  // 0b10 Device-nGRE memory
	MAIR_ATTR_DEVICE_GRE    = 3,  // 0b11 Device-GRE memory
};

#if \
	defined(HAVE_bool)&&\
	defined(HAVE_uint8_t)&&\
	defined(HAVE_uint16_t)&&\
	defined(HAVE_uint32_t)&&\
	defined(HAVE_uint64_t)&&\
	defined(cdecl_attr_packed)
/*
 * D19.2.100 MAIR_EL1, Memory Attribute Indirection Register (EL1)
 * The MAIR_EL1 characteristics are:
 * Purpose
 *     Provides the memory attribute encodings corresponding to the possible AttrIndx values in a
 *     Long-descriptor format translation table entry for stage 1 translations at EL1.
 * Configurations
 *     AArch64 System register MAIR_EL1 bits [31:0] are architecturally mapped to AArch32 System register PRRR[31:0] when TTBCR.EAE == 0.
 *     AArch64 System register MAIR_EL1 bits [31:0] are architecturally mapped to AArch32 System register MAIR0[31:0] when TTBCR.EAE == 1.
 *     AArch64 System register MAIR_EL1 bits [63:32] are architecturally mapped to AArch32 System register NMRR[31:0] when TTBCR.EAE == 0.
 *     AArch64 System register MAIR_EL1 bits [63:32] are architecturally mapped to AArch32 System register MAIR1[31:0] when TTBCR.EAE == 1.
 * Attributes
 *     MAIR_EL1 is a 64-bit register.
 */
union mair_attr_data{
	struct{
		uint8_t resv0:4;
		mair_attr_device device:2;
		uint8_t resv1:1;
		bool device_xs:1;
	}cdecl_attr_packed;
	struct{
		bool inner_write_alloc:1;
		bool inner_read_alloc:1;
		bool inner_write_back:1;
		bool inner_non_transient:1;
		bool outer_write_alloc:1;
		bool outer_read_alloc:1;
		bool outer_write_back:1;
		bool outer_non_transient:1;
	}cdecl_attr_packed;
	struct{
		uint8_t resv2:2;
		bool inner_non_cache:1;
		uint8_t resv3:3;
		bool outer_non_cache:1;
		uint8_t resv4:1;
	}cdecl_attr_packed;
	uint8_t value;
}cdecl_attr_packed;
union mair_data{
	mair_attr_data entry[8];
	uint64_t value;
}cdecl_attr_packed;
#define HAVE_mair_data
#endif

#if defined(header_func)&&defined(HAVE_uint8_t)
#if defined(HAVE_mair_data)
FUNC_RW_ELSS_SYSREG(mair,mair_data)
#endif
#endif
#endif
#endif
