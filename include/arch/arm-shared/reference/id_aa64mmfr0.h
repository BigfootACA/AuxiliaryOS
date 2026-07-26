/*
 *
 * Copyright (C) 2013-2023 Arm Limited or its affiliates. All rights reserved.
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * From Arm(C) Architecture Reference Manual for A-profile architecture
 * ARM DDI 0487J.a ID042523
 *
 */

#ifndef _ARM_REFERENCE_ID_AA64MMFR0_H
#define _ARM_REFERENCE_ID_AA64MMFR0_H
#ifndef _ASM_FILE
typedef union id_aa64mmfr0_data id_aa64mmfr0_data;
typedef enum id_aa64mmfr0_pa_range id_aa64mmfr0_pa_range;
typedef enum id_aa64mmfr0_asid id_aa64mmfr0_asid;
typedef enum id_aa64mmfr0_big_end id_aa64mmfr0_big_end;
typedef enum id_aa64mmfr0_sns_mem id_aa64mmfr0_sns_mem;
typedef enum id_aa64mmfr0_tgran4 id_aa64mmfr0_tgran4;
typedef enum id_aa64mmfr0_tgran4_2 id_aa64mmfr0_tgran4_2;
typedef enum id_aa64mmfr0_tgran16 id_aa64mmfr0_tgran16;
typedef enum id_aa64mmfr0_tgran16_2 id_aa64mmfr0_tgran16_2;
typedef enum id_aa64mmfr0_tgran64 id_aa64mmfr0_tgran64;
typedef enum id_aa64mmfr0_tgran64_2 id_aa64mmfr0_tgran64_2;
typedef enum id_aa64mmfr0_exs id_aa64mmfr0_exs;
typedef enum id_aa64mmfr0_fgt id_aa64mmfr0_fgt;
typedef enum id_aa64mmfr0_ecv id_aa64mmfr0_ecv;

enum id_aa64mmfr0_pa_range{
	ID_AA64MMFR0_PA_32_BITS = 0, // 0b0000 32 bits, 4GB
	ID_AA64MMFR0_PA_36_BITS = 1, // 0b0001 36 bits, 64GB
	ID_AA64MMFR0_PA_40_BITS = 2, // 0b0010 40 bits, 1TB
	ID_AA64MMFR0_PA_42_BITS = 3, // 0b0011 42 bits, 4TB
	ID_AA64MMFR0_PA_44_BITS = 4, // 0b0100 44 bits, 16TB
	ID_AA64MMFR0_PA_48_BITS = 5, // 0b0101 48 bits, 256TB
	ID_AA64MMFR0_PA_52_BITS = 6, // 0b0110 52 bits, 4PB
};

enum id_aa64mmfr0_asid{
	ID_AA64MMFR0_ASID_8BITS  = 0, // 0b0000 8 bits
	ID_AA64MMFR0_ASID_16BITS = 2, // 0b0010 16 bits
};

enum id_aa64mmfr0_big_end{
	ID_AA64MMFR0_BIG_END_DISABLED = 0, // 0b0000 No mixed-endian support
	ID_AA64MMFR0_BIG_END_ENABLED  = 1, // 0b0001 Mixed-endian support
};

enum id_aa64mmfr0_sns_mem{
	ID_AA64MMFR0_SNS_MEM_DISABLED = 0, // 0b0000 Does not support a distinction between Secure and Non-secure Memory
	ID_AA64MMFR0_SNS_MEM_ENABLED  = 1, // 0b0001 Does support a distinction between Secure and Non-secure Memory
};

enum id_aa64mmfr0_tgran16{
	ID_AA64MMFR0_TGRAN16_DISABLED   = 0, // 0b0000 16KB granule not supported
	ID_AA64MMFR0_TGRAN16_ENABLED    = 1, // 0b0001 16KB granule supported
	ID_AA64MMFR0_TGRAN16_WITH_52BIT = 2, // 0b0010 16KB granule with 52-bit addresses
};

enum id_aa64mmfr0_tgran16_2{
	ID_AA64MMFR0_TGRAN16_2_INHERIT    = 0, // 0b0000 Use value of ID_AA64MMFR0_EL1.TGran16
	ID_AA64MMFR0_TGRAN16_2_DISABLED   = 1, // 0b0001 16KB granule not supported at stage 2.
	ID_AA64MMFR0_TGRAN16_2_ENABLED    = 2, // 0b0010 16KB granule supported at stage 2.
	ID_AA64MMFR0_TGRAN16_2_WITH_52BIT = 3, // 0b0011 16KB granule supported at stage 2 with 52-bit addresses
};

enum id_aa64mmfr0_tgran64{
	ID_AA64MMFR0_TGRAN64_DISABLED   = 0, // 0b0000 64KB granule not supported
	ID_AA64MMFR0_TGRAN64_ENABLED    = 1, // 0b0001 64KB granule supported
};

enum id_aa64mmfr0_tgran64_2{
	ID_AA64MMFR0_TGRAN64_2_INHERIT  = 0, // 0b0000 use value of ID_AA64MMFR0_EL1.TGran64
	ID_AA64MMFR0_TGRAN64_2_DISABLED = 1, // 0b0001 64KB granule not supported
	ID_AA64MMFR0_TGRAN64_2_ENABLED  = 2, // 0b0010 64KB granule supported
};

enum id_aa64mmfr0_tgran4{
	ID_AA64MMFR0_TGRAN4_ENABLED    = 0, // 0b0000  4KB granule supported
	ID_AA64MMFR0_TGRAN4_WITH_52BIT = 1, // 0b0001  4KB granule with 52-bit addresses
	ID_AA64MMFR0_TGRAN4_DISABLED   = 2, // 0b0010  4KB granule not supported
};

enum id_aa64mmfr0_tgran4_2{
	ID_AA64MMFR0_TGRAN4_2_INHERIT    = 0, // 0b0000 use value of ID_AA64MMFR0_EL1.TGran4
	ID_AA64MMFR0_TGRAN4_2_ENABLED    = 1, // 0b0001 4KB granule supported
	ID_AA64MMFR0_TGRAN4_2_WITH_52BIT = 2, // 0b0010 4KB granule with 52-bit addresses
	ID_AA64MMFR0_TGRAN4_2_DISABLED   = 3, // 0b0011 4KB granule not supported
};

enum id_aa64mmfr0_exs{
	ID_AA64MMFR0_EXS_SUPPORTED   = 0, // 0b0000 All exception entries and exits are context synchronization events
	ID_AA64MMFR0_EXS_UNSUPPORTED = 1, // 0b0001 Non-context synchronizing exception entry and exit are supported
};

enum id_aa64mmfr0_fgt{
	ID_AA64MMFR0_FGT_IMPLEMENTED   = 0, // 0b0000 Fine-grained trap controls are not implemented
	ID_AA64MMFR0_FGT_UNIMPLEMENTED = 1, // 0b0001 Fine-grained trap controls are implemented
};

enum id_aa64mmfr0_ecv{
	ID_AA64MMFR0_ECV_UNIMPLEMENTED = 0, // 0b0000 Enhanced Counter Virtualization is not implemented
	ID_AA64MMFR0_ECV_IMPLEMENTED   = 1, // 0b0001 Enhanced Counter Virtualization is implemented
	ID_AA64MMFR0_ECV_ADVANCE       = 2, // 0b0010 Implemented more registers than 0b0001
};

#if \
	defined(HAVE_bool)&&\
	defined(HAVE_uint8_t)&&\
	defined(HAVE_uint16_t)&&\
	defined(HAVE_uint32_t)&&\
	defined(HAVE_uint64_t)&&\
	defined(cdecl_attr_packed)
union id_aa64mmfr0_data{
	struct{
		/*
		 * PARange, bits [3:0]
		 *     Physical Address range supported.
		 *     Defined values are:
		 *     0b0000  32 bits, 4GB.
		 *     0b0001  36 bits, 64GB.
		 *     0b0010  40 bits, 1TB.
		 *     0b0011  42 bits, 4TB.
		 *     0b0100  44 bits, 16TB.
		 *     0b0101  48 bits, 256TB.
		 *     0b0110  When FEAT_LPA is implemented or FEAT_LPA2 is implemented: 52 bits, 4PB.
		 *     All other values are reserved.
		 */
		id_aa64mmfr0_pa_range PARange:4;

		/*
		 * ASIDBits, bits [7:4]
		 *     Number of ASID bits.
		 *     Defined values are:
		 *     0b0000  8 bits.
		 *     0b0010  16 bits.
		 *     All other values are reserved.
		 */
		id_aa64mmfr0_asid ASIDBits:4;

		/*
		 * BigEnd, bits [11:8]
		 *     Indicates support for mixed-endian configuration.
		 *     Defined values are:
		 *     0b0000  No mixed-endian support. The SCTLR_ELx.EE bits have a fixed value.
		 *             See the BigEndEL0 field, bits[19:16], for whether EL0 supports mixed-endian
		 *     0b0001  Mixed-endian support. The SCTLR_ELx.EE and SCTLR_EL1.E0E bits can be configured.
		 *     All other values are reserved.
		 */
		id_aa64mmfr0_big_end BigEnd:4;

		/*
		 * SNSMem, bits [15:12]
		 *     Indicates support for a distinction between Secure and Non-secure Memory.
		 *     Defined values are:
		 *     0b0000  Does not support a distinction between Secure and Non-secure Memory.
		 *     0b0001  Does support a distinction between Secure and Non-secure Memory.
		 *     Note
		 *     If EL3 is implemented, the value 0b0000 is not permitted.
		 *     All other values are reserved.
		 */
		id_aa64mmfr0_sns_mem SNSMem:4;

		/*
		 * BigEndEL0, bits [19:16]
		 *     Indicates support for mixed-endian at EL0 only.
		 *     Defined values are:
		 *     0b0000  No mixed-endian support at EL0. The SCTLR_EL1.E0E bit has a fixed value.
		 *     0b0001  Mixed-endian support at EL0. The SCTLR_EL1.E0E bit can be configured.
		 *     All other values are reserved.
		 *     This field is invalid and is RES0 if ID_AA64MMFR0_EL1.BigEnd is not 0b0000.
		 */
		id_aa64mmfr0_big_end BigEndEL0:4;

		/*
		 * TGran16, bits [23:20]
		 *     Indicates support for 16KB memory translation granule size.
		 *     Defined values are:
		 *     0b0000  16KB granule not supported.
		 *     0b0001  16KB granule supported.
		 *     0b0010  When FEAT_LPA2 is implemented: 16KB granule supports 52-bit input addresses and can
		 *             describe 52-bit output addresses.
		 *     All other values are reserved.
		 */
		id_aa64mmfr0_tgran16 TGran16:4;

		/*
		 * TGran64, bits [27:24]
		 *     Indicates support for 64KB memory translation granule size.
		 *     Defined values are:
		 *     0b0000  64KB granule supported.
		 *     0b1111  64KB granule not supported.
		 *     All other values are reserved.
		 */
		id_aa64mmfr0_tgran64 TGran64:4;

		/*
		 * TGran4, bits [31:28]
		 *     Indicates support for 4KB memory translation granule size.
		 *     Defined values are:
		 *     0b0000  4KB granule supported.
		 *     0b0001  When FEAT_LPA2 is implemented: 4KB granule supports 52-bit input addresses and can
		 *             describe 52-bit output addresses.
		 *     0b1111  4KB granule not supported.
		 *     All other values are reserved.
		 */
		id_aa64mmfr0_tgran4 TGran4:4;

		/*
		 * TGran16_2, bits [35:32]
		 *     Indicates support for 16KB memory granule size at stage 2.
		 *     Defined values are:
		 *     0b0000  Support for 16KB granule at stage 2 is identified in the ID_AA64MMFR0_EL1.TGran16 field.
		 *     0b0001  16KB granule not supported at stage 2.
		 *     0b0010  16KB granule supported at stage 2.
		 *     0b0011  When FEAT_LPA2 is implemented: 16KB granule at stage 2 supports 52-bit input addresses
		 *             and can describe 52-bit output addresses.
		 *     All other values are reserved.
		 *     The 0b0000 value is deprecated.
		 *     Note
		 *     This field does not follow the standard ID scheme.
		 *     See Alternative ID scheme used for ID_AA64MMFR0_EL1 stage 2 granule sizes on page D19-6338 for
		 *     more information.
		 */
		id_aa64mmfr0_tgran16_2 TGran16_2:4;

		/*
		 * TGran64_2, bits [39:36]
		 *     Indicates support for 64KB memory granule size at stage 2.
		 *     Defined values are:
		 *     0b0000  Support for 64KB granule at stage 2 is identified in the ID_AA64MMFR0_EL1.TGran64 field.
		 *     0b0001  64KB granule not supported at stage 2.
		 *     0b0010  64KB granule supported at stage 2.
		 *     All other values are reserved.
		 *     The 0b0000 value is deprecated.
		 *     Note
		 *     This field does not follow the standard ID scheme.
		 *     See Alternative ID scheme used for ID_AA64MMFR0_EL1 stage 2 granule sizes on page D19-6338 for more information.
		 */
		id_aa64mmfr0_tgran64_2 TGran64_2:4;

		/*
		 * TGran4_2, bits [43:40]
		 *     Indicates support for 4KB memory granule size at stage 2.
		 *     Defined values are:
		 *     0b0000  Support for 4KB granule at stage 2 is identified in the ID_AA64MMFR0_EL1.TGran4 field.
		 *     0b0001  4KB granule not supported at stage 2.
		 *     0b0010  4KB granule supported at stage 2.
		 *     0b0011  When FEAT_LPA2 is implemented: 4KB granule at stage 2 supports 52-bit input addresses and can describe 52-bit output addresses.
		 *     All other values are reserved.
		 *     The 0b0000 value is deprecated.
		 *     Note
		 *     This field does not follow the standard ID scheme.
		 *     See Alternative ID scheme used for ID_AA64MMFR0_EL1 stage 2 granule sizes on page D19-6338 for more information.
		 */
		id_aa64mmfr0_tgran4_2 TGran4_2:4;

		/*
		 * ExS, bits [47:44]
		 *     Indicates support for disabling context synchronizing exception entry and exit.
		 *     Defined values are:
		 *     0b0000  All exception entries and exits are context synchronization events.
		 *     0b0001  Non-context synchronizing exception entry and exit are supported.
		 *     All other values are reserved.
		 *     FEAT_ExS implements the functionality identified by the value 0b0001.
		 */
		id_aa64mmfr0_exs ExS:4;

		/*
		 * Bits [55:48]
		 *     Reserved, RES0.
		 */
		uint16_t RES0:8;

		/*
		 * FGT, bits [59:56]
		 *     Indicates presence of the Fine-Grained Trap controls.
		 *     Defined values are:
		 *     0b0000  Fine-grained trap controls are not implemented.
		 *     0b0001  Fine-grained trap controls are implemented. Supports:
		 *             - If EL2 is implemented, the HAFGRTR_EL2, HDFGRTR_EL2, HDFGWTR_EL2, HFGRTR_EL2,
		 *               HFGITR_EL2 and HFGWTR_EL2 registers, and their associated traps.
		 *             - If EL2 is implemented, MDCR_EL2.TDCC.
		 *             - If EL3 is implemented, MDCR_EL3.TDCC.
		 *             - If both EL2 and EL3 are implemented, SCR_EL3.FGTEn.
		 *     All other values are reserved.
		 *     FEAT_FGT implements the functionality identified by the value 0b0001
		 *     From Armv8.6, the value 0b0000 is not permitted.
		 */
		id_aa64mmfr0_fgt FGT:4;

		/*
		 * ECV, bits [63:60]
		 *     Indicates presence of Enhanced Counter Virtualization.
		 *     Defined values are:
		 *     0b0000  Enhanced Counter Virtualization is not implemented.
		 *     0b0001  Enhanced Counter Virtualization is implemented.
		 *             Supports CNTHCTL_EL2.{EL1TVT, EL1TVCT, EL1NVPCT, EL1NVVCT, EVNTIS},
		 *             CNTKCTL_EL1.EVNTIS, CNTPCTSS_EL0 counter views, and CNTVCTSS_EL0 counter views.
		 *             Extends the PMSCR_EL1.PCT, PMSCR_EL2.PCT, TRFCR_EL1.TS, and TRFCR_EL2.TS fields.
		 *     0b0010  As 0b0001, and also includes support for CNTHCTL_EL2.ECV and CNTPOFF_EL2.
		 *     All other values are reserved.
		 *     FEAT_ECV implements the functionality identified by the values 0b0001 and 0b0010.
		 *     From Armv8.6, the only permitted values are 0b0001 and 0b0010.
		 */
		id_aa64mmfr0_ecv ECV:4;
	}cdecl_attr_packed;
	uint64_t value;
}cdecl_attr_packed;
#define HAVE_id_aa64mmfr0_data
#endif

#if defined(header_func)&&defined(HAVE_uint8_t)
header_func force_inline uint8_t bit_from_id_aa64mmfr0_pa_range(id_aa64mmfr0_pa_range pa){
	switch(pa){
		case ID_AA64MMFR0_PA_32_BITS:return 32;
		case ID_AA64MMFR0_PA_36_BITS:return 36;
		case ID_AA64MMFR0_PA_40_BITS:return 40;
		case ID_AA64MMFR0_PA_42_BITS:return 42;
		case ID_AA64MMFR0_PA_44_BITS:return 44;
		case ID_AA64MMFR0_PA_48_BITS:return 48;
		case ID_AA64MMFR0_PA_52_BITS:return 52;
		default:return 0;
	}
}
header_func force_inline id_aa64mmfr0_pa_range bit_to_id_aa64mmfr0_pa_range(uint8_t bit){
	switch(bit){
		case 32:return ID_AA64MMFR0_PA_32_BITS;
		case 36:return ID_AA64MMFR0_PA_36_BITS;
		case 40:return ID_AA64MMFR0_PA_40_BITS;
		case 42:return ID_AA64MMFR0_PA_42_BITS;
		case 44:return ID_AA64MMFR0_PA_44_BITS;
		case 48:return ID_AA64MMFR0_PA_48_BITS;
		case 52:return ID_AA64MMFR0_PA_52_BITS;
		default:return (1<<4)-1;
	}
}
#if defined(HAVE_id_aa64mmfr0_data)
header_func force_inline uint8_t id_aa64mmfr0_get_pa_range_bit(id_aa64mmfr0_data r){
	return bit_from_id_aa64mmfr0_pa_range(r.PARange);
}
FUNC_RD_SYSREG(id_aa64mmfr0_el1,id_aa64mmfr0_data)
header_func force_inline uint8_t arm_get_phy_addr_bits(void){
	return id_aa64mmfr0_get_pa_range_bit(arm_read_id_aa64mmfr0_el1());
}
#endif
#endif
#endif
#define ID_AA64MMFR0_PA_RANGE_BIT_LEN          4
#define ID_AA64MMFR0_PA_RANGE_BIT_OFF          0
#define ID_AA64MMFR0_PA_RANGE_VAL_32_BITS      0
#define ID_AA64MMFR0_PA_RANGE_VAL_36_BITS      1
#define ID_AA64MMFR0_PA_RANGE_VAL_40_BITS      2
#define ID_AA64MMFR0_PA_RANGE_VAL_42_BITS      3
#define ID_AA64MMFR0_PA_RANGE_VAL_44_BITS      4
#define ID_AA64MMFR0_PA_RANGE_VAL_48_BITS      5
#define ID_AA64MMFR0_PA_RANGE_VAL_52_BITS      6

#define ID_AA64MMFR0_ASID_BITS_BIT_LEN         4
#define ID_AA64MMFR0_ASID_BITS_BIT_OFF         4
#define ID_AA64MMFR0_ASID_VAL_8BITS            1
#define ID_AA64MMFR0_ASID_VAL_16BITS           2

#define ID_AA64MMFR0_BIGEND_BIT_LEN            4
#define ID_AA64MMFR0_BIGEND_BIT_OFF            8
#define ID_AA64MMFR0_BIGEND_VAL_DISABLED       0
#define ID_AA64MMFR0_BIGEND_VAL_ENABLED        1

#define ID_AA64MMFR0_SNSMEM_BIT_LEN            4
#define ID_AA64MMFR0_SNSMEM_BIT_OFF            12
#define ID_AA64MMFR0_SNSMEM_VAL_DISABLED       0
#define ID_AA64MMFR0_SNSMEM_VAL_ENABLED        1

#define ID_AA64MMFR0_BIGEND_EL0_BIT_LEN        4
#define ID_AA64MMFR0_BIGEND_EL0_BIT_OFF        16
#define ID_AA64MMFR0_BIGEND_EL0_VAL_DISABLED   0
#define ID_AA64MMFR0_BIGEND_EL0_VAL_ENABLED    1

#define ID_AA64MMFR0_TGRAN16_BIT_LEN           4
#define ID_AA64MMFR0_TGRAN16_BIT_OFF           20
#define ID_AA64MMFR0_TGRAN16_VAL_DISABLED      0
#define ID_AA64MMFR0_TGRAN16_VAL_ENABLED       1
#define ID_AA64MMFR0_TGRAN16_VAL_WITH_52BIT    2

#define ID_AA64MMFR0_TGRAN16_2_VAL_INHERIT     0
#define ID_AA64MMFR0_TGRAN16_2_VAL_DISABLED    1
#define ID_AA64MMFR0_TGRAN16_2_VAL_ENABLED     2
#define ID_AA64MMFR0_TGRAN16_2_VAL_WITH_52BIT  3

#define ID_AA64MMFR0_TGRAN64_BIT_LEN           4
#define ID_AA64MMFR0_TGRAN64_BIT_OFF           24
#define ID_AA64MMFR0_TGRAN64_VAL_DISABLED      0
#define ID_AA64MMFR0_TGRAN64_VAL_ENABLED       1

#define ID_AA64MMFR0_TGRAN4_BIT_LEN            4
#define ID_AA64MMFR0_TGRAN4_BIT_OFF            28
#define ID_AA64MMFR0_TGRAN4_VAL_ENABLED        0
#define ID_AA64MMFR0_TGRAN4_VAL_WITH_52BIT     1
#define ID_AA64MMFR0_TGRAN4_VAL_DISABLED       2
#define ID_AA64MMFR0_TGRAN16_2_BIT_LEN         4
#define ID_AA64MMFR0_TGRAN16_2_BIT_OFF         32

#define ID_AA64MMFR0_TGRAN64_2_BIT_LEN         4
#define ID_AA64MMFR0_TGRAN64_2_BIT_OFF         36
#define ID_AA64MMFR0_TGRAN64_2_VAL_INHERIT     0
#define ID_AA64MMFR0_TGRAN64_2_VAL_DISABLED    1
#define ID_AA64MMFR0_TGRAN64_2_VAL_ENABLED     2

#define ID_AA64MMFR0_TGRAN4_2_BIT_LEN          4
#define ID_AA64MMFR0_TGRAN4_2_BIT_OFF          40
#define ID_AA64MMFR0_TGRAN4_2_VAL_INHERIT      0
#define ID_AA64MMFR0_TGRAN4_2_VAL_ENABLED      1
#define ID_AA64MMFR0_TGRAN4_2_VAL_WITH_52BIT   2
#define ID_AA64MMFR0_TGRAN4_2_VAL_DISABLED     3

#define ID_AA64MMFR0_EXS_BIT_LEN               4
#define ID_AA64MMFR0_EXS_BIT_OFF               44
#define ID_AA64MMFR0_EXS_VAL_SUPPORTED         0
#define ID_AA64MMFR0_EXS_VAL_UNSUPPORTED       1

#define ID_AA64MMFR0_FGT_BIT_LEN               4
#define ID_AA64MMFR0_FGT_BIT_OFF               56
#define ID_AA64MMFR0_FGT_VAL_IMPLEMENTED       0
#define ID_AA64MMFR0_FGT_VAL_UNIMPLEMENTED     1

#define ID_AA64MMFR0_ECV_BIT_LEN               4
#define ID_AA64MMFR0_ECV_BIT_OFF               60
#define ID_AA64MMFR0_ECV_VAL_UNIMPLEMENTED     0
#define ID_AA64MMFR0_ECV_VAL_IMPLEMENTED       1
#define ID_AA64MMFR0_ECV_VAL_ADVANCE           2

#endif
