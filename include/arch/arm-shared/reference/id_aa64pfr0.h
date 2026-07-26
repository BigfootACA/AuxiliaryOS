/*
 *
 * Copyright (C) 2013-2023 Arm Limited or its affiliates. All rights reserved.
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * From Arm(C) Architecture Reference Manual for A-profile architecture
 * ARM DDI 0487J.a ID042523
 *
 */

#ifndef _ARM_REFERENCE_ID_AA64PFR0_H
#define _ARM_REFERENCE_ID_AA64PFR0_H
#ifndef _ASM_FILE
typedef union id_aa64pfr0_data id_aa64pfr0_data;
typedef enum id_aa64pfr0_el01 id_aa64pfr0_el01;
typedef enum id_aa64pfr0_el23 id_aa64pfr0_el23;
typedef enum id_aa64pfr0_fp id_aa64pfr0_fp;
typedef enum id_aa64pfr0_gic id_aa64pfr0_gic;
typedef enum id_aa64pfr0_ras id_aa64pfr0_ras;
typedef enum id_aa64pfr0_sve id_aa64pfr0_sve;
typedef enum id_aa64pfr0_sel2 id_aa64pfr0_sel2;
typedef enum id_aa64pfr0_amu id_aa64pfr0_amu;
typedef enum id_aa64pfr0_dit id_aa64pfr0_dit;
typedef enum id_aa64pfr0_rme id_aa64pfr0_rme;
typedef enum id_aa64pfr0_csv2 id_aa64pfr0_csv2;
typedef enum id_aa64pfr0_csv3 id_aa64pfr0_csv3;

enum id_aa64pfr0_el01{
	ID_AA64PFR0_EL01_ONLY_A64 = 1, // 0b0001  EL0/EL1 can be executed in AArch64 state only.
	ID_AA64PFR0_EL01_A64_A32  = 2, // 0b0010  EL0/EL1 can be executed in either AArch64 or AArch32 state.
};

enum id_aa64pfr0_el23{
	ID_AA64PFR0_EL23_UNIMPLEMENTED = 0, // 0b0000  EL2/EL3 is not implemented
	ID_AA64PFR0_EL23_ONLY_A64      = 1, // 0b0001  EL2/EL3 can be executed in AArch64 state only
	ID_AA64PFR0_EL23_A64_A32       = 2, // 0b0010  EL2/EL3 can be executed in either AArch64 or AArch32 state
};

enum id_aa64pfr0_fp{
	ID_AA64PFR0_FP_IMPLEMENTED   = 0,  // 0b0000  implementation with FP support that not include the FEAT_FP16
	ID_AA64PFR0_FP_WITH_FP16     = 1,  // 0b0001  implementation with FP support that includes the FEAT_FP16
	ID_AA64PFR0_FP_UNIMPLEMENTED = 15, // 0b1111  implementation without FP support
};

enum id_aa64pfr0_gic{
	ID_AA64PFR0_GIC_UNIMPLEMENTED = 0, // 0b0000  GIC registers not implemented
	ID_AA64PFR0_GIC_WITH_4_0      = 1, // 0b0001  register to versions 3.0 and 4.0 of GIC is supported
	ID_AA64PFR0_GIC_WITH_4_1      = 3, // 0b0011  register to version 4.1 of GIC is supported
};

enum id_aa64pfr0_ras{
	ID_AA64PFR0_RAS_UNIMPLEMENTED = 0, // 0b0000  No RAS Extension
	ID_AA64PFR0_RAS_IMPLEMENTED   = 1, // 0b0001  RAS Extension implemented
	ID_AA64PFR0_RAS_WITH_1_1      = 2, // 0b0010  RAS Extension implemented with version 1.1
};

enum id_aa64pfr0_sve{
	ID_AA64PFR0_SVE_UNIMPLEMENTED = 0, // 0b0000  SVE architectural state and programmers' model are not implemented
	ID_AA64PFR0_SVE_IMPLEMENTED   = 1, // 0b0001  SVE architectural state and programmers' model are implemented
};

enum id_aa64pfr0_sel2{
	ID_AA64PFR0_SEL2_UNIMPLEMENTED = 0, // 0b0000  Secure EL2 is not implemented
	ID_AA64PFR0_SEL2_IMPLEMENTED   = 1, // 0b0001  Secure EL2 is implemented
};

enum id_aa64pfr0_amu{
	ID_AA64PFR0_AMU_UNIMPLEMENTED = 0, // 0b0000  Activity Monitors Extension is not implemented
	ID_AA64PFR0_AMU_IMPLEMENTED   = 1, // 0b0001  FEAT_AMUv1 is implemented
	ID_AA64PFR0_AMU_WITH_1_1      = 2, // 0b0010  FEAT_AMUv1p1 is implemented
};

enum id_aa64pfr0_dit{
	ID_AA64PFR0_DIT_UNIMPLEMENTED = 0, // 0b0000  AArch64 does not guarantee constant execution time of any instructions
	ID_AA64PFR0_DIT_IMPLEMENTED   = 1, // 0b0001  AArch64 provides the PSTATE.DIT mechanism to guarantee constant execution time of certain instructions
};

enum id_aa64pfr0_rme{
	ID_AA64PFR0_RME_UNIMPLEMENTED = 0, // 0b0000  Realm Management Extension not implemented
	ID_AA64PFR0_RME_IMPLEMENTED   = 1, // 0b0001  RMEv1 is implemented
};

enum id_aa64pfr0_csv2{
	ID_AA64PFR0_CSV2_UNIMPLEMENTED = 0, // 0b0000  The implementation does not disclose whether FEAT_CSV2 is implemented.
	ID_AA64PFR0_CSV2_WITH_1        = 1, // 0b0001  FEAT_CSV2 is implemented, but FEAT_CSV2_2 and FEAT_CSV2_3 are not implemented.
	ID_AA64PFR0_CSV2_WITH_2        = 2, // 0b0010  FEAT_CSV2_2 is implemented, but FEAT_CSV2_3 is not implemented.
	ID_AA64PFR0_CSV2_WITH_3        = 3, // 0b0011  FEAT_CSV2_3 is implemented.
};

enum id_aa64pfr0_csv3{
	ID_AA64PFR0_CSV3_UNIMPLEMENTED = 0, // 0b0000  CSV3 is not implemented
	ID_AA64PFR0_CSV3_IMPLEMENTED   = 1, // 0b0001  CSV3 is implemented
};

#if \
	defined(HAVE_bool)&&\
	defined(HAVE_uint8_t)&&\
	defined(HAVE_uint16_t)&&\
	defined(HAVE_uint32_t)&&\
	defined(HAVE_uint64_t)&&\
	defined(cdecl_attr_packed)
/*
 * D19.2.69 ID_AA64PFR0_EL1, AArch64 Processor Feature Register 0
 * The ID_AA64PFR0_EL1 characteristics are:
 * Purpose
 *     Provides additional information about implemented PE features in AArch64 state.
 *     For general information about the interpretation of the ID registers, see Principles of the ID scheme
 *     for fields in ID registers on page D19-6335.
 * Configurations
 *     The external register EDPFR gives information from this register.
 * Attributes
 *     ID_AA64PFR0_EL1 is a 64-bit register.
 */
union id_aa64pfr0_data{
	struct{
		/*
		 * EL0, bits [3:0]
		 *     EL0 Exception level handling. Defined values are:
		 *     0b0001  EL0 can be executed in AArch64 state only.
		 *     0b0010  EL0 can be executed in either AArch64 or AArch32 state.
		 *     All other values are reserved.
		 */
		id_aa64pfr0_el01 EL0:4;
		/*
		 * EL1, bits [7:4]
		 *     EL1 Exception level handling. Defined values are:
		 *     0b0001  EL1 can be executed in AArch64 state only.
		 *     0b0010  EL1 can be executed in either AArch64 or AArch32 state.
		 *     All other values are reserved.
		 */
		id_aa64pfr0_el01 EL1:4;
		/*
		 * EL2, bits [11:8]
		 *     EL2 Exception level handling. Defined values are:
		 *     0b0000  EL2 is not implemented.
		 *     0b0001  EL2 can be executed in AArch64 state only.
		 *     0b0010  EL2 can be executed in either AArch64 or AArch32 state.
		 *     All other values are reserved.
		 */
		id_aa64pfr0_el23 EL2:4;
		/*
		 * EL3, bits [15:12]
		 *     EL3 Exception level handling. Defined values are:
		 *     0b0000  EL3 is not implemented.
		 *     0b0001  EL3 can be executed in AArch64 state only.
		 *     0b0010  EL3 can be executed in either AArch64 or AArch32 state.
		 *     All other values are reserved.
		 */
		id_aa64pfr0_el23 EL3:4;
		/*
		 * FP, bits [19:16]
		 *     Floating-point. Defined values are:
		 *     0b0000  Floating-point is implemented, and includes support for:
		 *             - Single-precision and double-precision floating-point types.
		 *             - Conversions between single-precision and half-precision data types, and
		 *               double-precision and half-precision data types.
		 *     0b0001  As for 0b0000, and also includes support for half-precision floating-point arithmetic.
		 *     0b1111  Floating-point is not implemented.
		 *     All other values are reserved.
		 *     This field must have the same value as the AdvSIMD field.
		 *     The permitted values are:
		 *     - 0b0000 in an implementation with floating-point support that does not include the FEAT_FP16 extension.
		 *     - 0b0001 in an implementation with floating-point support that includes the FEAT_FP16 extension.
		 *     - 0b1111 in an implementation without floating-point support.
		 */
		id_aa64pfr0_fp FP:4;
		/*
		 * AdvSIMD, bits [23:20]
		 *     Advanced SIMD. Defined values are:
		 *     0b0000  Advanced SIMD is implemented, including support for the following SISD and SIMD
		 *             operations:
		 *             - Integer byte, halfword, word and doubleword element operations.
		 *             - Single-precision and double-precision floating-point arithmetic.
		 *             - Conversions between single-precision and half-precision data types, and
		 *               double-precision and half-precision data types.
		 *     0b0001  As for 0b0000, and also includes support for half-precision floating-point arithmetic.
		 *     0b1111  Advanced SIMD is not implemented.
		 *     All other values are reserved.
		 *     This field must have the same value as the FP field.
		 *     The permitted values are:
		 *     - 0b0000 in an implementation with Advanced SIMD support that does not include the FEAT_FP16
		 *       extension.
		 *     - 0b0001 in an implementation with Advanced SIMD support that includes the FEAT_FP16 extension.
		 *     - 0b1111 in an implementation without Advanced SIMD support.
		 */
		id_aa64pfr0_fp AdvSIMD:4;
		/*
		 * GIC, bits [27:24]
		 *     System register GIC CPU interface. Defined values are:
		 *     0b0000  GIC CPU interface system registers not implemented.
		 *     0b0001  System register interface to versions 3.0 and 4.0 of the GIC CPU interface is supported.
		 *     0b0011  System register interface to version 4.1 of the GIC CPU interface is supported.
		 *     All other values are reserved.
		 */
		id_aa64pfr0_gic GIC:4;
		/*
		 * RAS, bits [31:28]
		 *     RAS Extension version. Defined values are:
		 *     0b0000  No RAS Extension.
		 *     0b0001  RAS Extension implemented.
		 *     0b0010  FEAT_RASv1p1 implemented and, if EL3 is implemented, FEAT_DoubleFault implemented.
		 *             As 0b0001, and adds support for:
		 *             - If EL3 is implemented, FEAT_DoubleFault.
		 *             - Additional ERXMISC<m>_EL1 System registers.
		 *             - Additional System registers ERXPFGCDN_EL1, ERXPFGCTL_EL1, and ERXPFGF_EL1, and the
		 *               SCR_EL3.FIEN and HCR_EL2.FIEN trap controls, to support the optional RAS Common Fault
		 *               Injection Model Extension.
		 *               Error records accessed through System registers conform to RAS System Architecture
		 *               v1.1, which includes simplifications to ERR<n>STATUS and support for the optional
		 *               RAS Timestamp and RAS Common Fault Injection Model Extensions.
		 *     All other values are reserved.
		 *     FEAT_RAS implements the functionality identified by the value 0b0001.
		 *     FEAT_RASv1p1 and FEAT_DoubleFault implement the functionality identified by the value 0b0010.
		 *     In Armv8.0 and Armv8.1, the permitted values are 0b0000 and 0b0001.
		 *     From Armv8.2, the value 0b0000 is not permitted.
		 *     From Armv8.4, if FEAT_DoubleFault is implemented or ERRIDR_EL1.NUM is nonzero, the value 0b0001
		 *     is not permitted.
		 *     ----Note----
		 *     When the value of this field is 0b0001, ID_AA64PFR1_EL1.RAS_frac indicates whether
		 *     FEAT_RASv1p1 is implemented.
		 *     ------------
		 */
		id_aa64pfr0_ras RAS:4;
		/*
		 * SVE, bits [35:32]
		 *     Scalable Vector Extension. Defined values are:
		 *     0b0000  SVE architectural state and programmers' model are not implemented.
		 *     0b0001  SVE architectural state and programmers' model are implemented.
		 *     All other values are reserved.
		 *     FEAT_SVE implements the functionality identified by the value 0b0001.
		 *     If implemented, refer to ID_AA64ZFR0_EL1 for information about which SVE instructions
		 *     are available.
		 */
		id_aa64pfr0_sve SVE:4;
		/*
		 * SEL2, bits [39:36]
		 *     Secure EL2. Defined values are:
		 *     0b0000  Secure EL2 is not implemented.
		 *     0b0001  Secure EL2 is implemented.
		 *     All other values are reserved.
		 *     FEAT_SEL2 implements the functionality identified by the value 0b0001.
		 */
		id_aa64pfr0_sel2 SEL2:4;
		/*
		 * MPAM, bits [43:40]
		 *     Indicates the major version number of support for the MPAM Extension.
		 *     Defined values are:
		 *     0b0000  The major version number of the MPAM extension is 0.
		 *     0b0001  The major version number of the MPAM extension is 1.
		 *     All other values are reserved.
		 *     When combined with the minor version number from ID_AA64PFR1_EL1.MPAM_frac,
		 *     the "major.minor" version is:
		 *     ---------------------------------------------
		 *     MPAM Extension version    MPAM      MPAM_frac
		 *     ---------------------------------------------
		 *     Not implemented.          0b0000    0b0000
		 *     v0.1 is implemented.      0b0000    0b0001
		 *     v1.0 is implemented.      0b0001    0b0000
		 *     v1.1 is implemented.      0b0001    0b0001
		 *     ---------------------------------------------
		 *     For more information, see FEAT_MPAM.
		 */
		uint32_t MPAM:4;
		/*
		 * AMU, bits [47:44]
		 *     Indicates support for Activity Monitors Extension. Defined values are:
		 *     0b0000  Activity Monitors Extension is not implemented.
		 *     0b0001  FEAT_AMUv1 is implemented.
		 *     0b0010  FEAT_AMUv1p1 is implemented. As 0b0001 and adds support for virtualization of the
		 *             activity monitor event counters.
		 *     All other values are reserved.
		 *     FEAT_AMUv1 implements the functionality identified by the value 0b0001.
		 *     FEAT_AMUv1p1 implements the functionality identified by the value 0b0010.
		 *     In Armv8.0, the only permitted value is 0b0000.
		 *     In Armv8.4, the permitted values are 0b0000 and 0b0001.
		 *     From Armv8.6, the permitted values are 0b0000, 0b0001, and 0b0010.
		 */
		id_aa64pfr0_amu AMU:4;
		/*
		 * DIT, bits [51:48]
		 *     Data Independent Timing. Defined values are:
		 *     0b0000  AArch64 does not guarantee constant execution time of any instructions.
		 *     0b0001  AArch64 provides the PSTATE.DIT mechanism to guarantee constant execution time of
		 *             certain instructions.
		 *     All other values are reserved.
		 *     FEAT_DIT implements the functionality identified by the value 0b0001.
		 *     From Armv8.4, the only permitted value is 0b0001.
		 */
		id_aa64pfr0_dit DIT:4;
		/*
		 * RME, bits [55:52]
		 *     Realm Management Extension (RME). Defined values are:
		 *     0b0000  Realm Management Extension not implemented.
		 *     0b0001  RMEv1 is implemented.
		 *     All other values are reserved.
		 *     FEAT_RME implements the functionality identified by the value 0b0001.
		 */
		id_aa64pfr0_rme RME:4;
		/*
		 * CSV2, bits [59:56]
		 *     Speculative use of out of context branch targets. Defined values are:
		 *     0b0000  The implementation does not disclose whether FEAT_CSV2 is implemented.
		 *     0b0001  FEAT_CSV2 is implemented, but FEAT_CSV2_2 and FEAT_CSV2_3 are not implemented.
		 *             ID_AA64PFR1_EL1.CSV2_frac determines whether either or both of FEAT_CSV2_1p1 or
		 *             FEAT_CSV2_1p2 are implemented.
		 *     0b0010  FEAT_CSV2_2 is implemented, but FEAT_CSV2_3 is not implemented.
		 *     0b0011  FEAT_CSV2_3 is implemented.
		 *     All other values are reserved.
		 *     FEAT_CSV2 implements the functionality identified by the value 0b0001.
		 *     FEAT_CSV2_2 implements the functionality identified by the value 0b0010.
		 *     FEAT_CSV2_3 implements the functionality identified by the feature 0b0011.
		 *     In Armv8.0, the permitted values are 0b0000, 0b0001, 0b0010, and 0b0011.
		 *     From Armv8.5, the permitted values are 0b0001, 0b0010, and 0b0011.
		 */
		id_aa64pfr0_csv2 CSV2:4;
		/*
		 * CSV3, bits [63:60]
		 *     Speculative use of faulting data. Defined values are:
		 *     0b0000  This PE does not disclose whether data loaded under speculation with a permission or
		 *             domain fault can be used to form an address or generate condition codes or SVE predicate
		 *             values to be used by other instructions in the speculative sequence.
		 *     0b0001  Data loaded under speculation with a permission or domain fault cannot be used to form an
		 *             address, generate condition codes, or generate SVE predicate values to be used by other
		 *             instructions in the speculative sequence. The execution timing of any other instructions
		 *             in the speculative sequence is not a function of the data loaded under speculation.
		 *     All other values are reserved.
		 *     FEAT_CSV3 implements the functionality identified by the value 0b0001.
		 *     In Armv8.0, the permitted values are 0b0000 and 0b0001.
		 *     From Armv8.5, the only permitted value is 0b0001.
		 *     If FEAT_E0PD is implemented, FEAT_CSV3 must be implemented.
		 */
		id_aa64pfr0_csv3 CSV3:4;
	}cdecl_attr_packed;
	uint64_t value;
}cdecl_attr_packed;
#define HAVE_id_aa64pfr0_data
#endif
#if defined(header_func)&&defined(HAVE_uint8_t)
#if defined(HAVE_id_aa64pfr0_data)
FUNC_RD_SYSREG(id_aa64pfr0_el1,id_aa64pfr0_data)
#endif
#endif
#endif
#define ID_AA64PFR0_EL0_BIT_LEN                    4
#define ID_AA64PFR0_EL0_BIT_OFF                    0
#define ID_AA64PFR0_EL0_VAL_ONLY_A64               1
#define ID_AA64PFR0_EL0_VAL_A64_A32                2

#define ID_AA64PFR0_EL1_BIT_LEN                    4
#define ID_AA64PFR0_EL1_BIT_OFF                    4
#define ID_AA64PFR0_EL1_VAL_ONLY_A64               1
#define ID_AA64PFR0_EL1_VAL_A64_A32                2

#define ID_AA64PFR0_EL2_BIT_LEN                    4
#define ID_AA64PFR0_EL2_BIT_OFF                    8
#define ID_AA64PFR0_EL2_VAL_UNIMPLEMENTED          0
#define ID_AA64PFR0_EL2_VAL_ONLY_A64               1
#define ID_AA64PFR0_EL2_VAL_A64_A32                2

#define ID_AA64PFR0_EL3_BIT_LEN                    4
#define ID_AA64PFR0_EL3_BIT_OFF                    12
#define ID_AA64PFR0_EL3_VAL_UNIMPLEMENTED          0
#define ID_AA64PFR0_EL3_VAL_ONLY_A64               1
#define ID_AA64PFR0_EL3_VAL_A64_A32                2

#define ID_AA64PFR0_FP_BIT_LEN                     4
#define ID_AA64PFR0_FP_BIT_OFF                     16
#define ID_AA64PFR0_FP_VAL_IMPLEMENTED             0
#define ID_AA64PFR0_FP_VAL_WITH_FP16               1
#define ID_AA64PFR0_FP_VAL_UNIMPLEMENTED           15

#define ID_AA64PFR0_ADV_SIMD_BIT_LEN               4
#define ID_AA64PFR0_ADV_SIMD_BIT_OFF               20
#define ID_AA64PFR0_ADV_SIMD_VAL_IMPLEMENTED       0
#define ID_AA64PFR0_ADV_SIMD_VAL_WITH_FP16         1
#define ID_AA64PFR0_ADV_SIMD_VAL_UNIMPLEMENTED     15

#define ID_AA64PFR0_GIC_BIT_LEN                    4
#define ID_AA64PFR0_GIC_BIT_OFF                    24
#define ID_AA64PFR0_GIC_VAL_UNIMPLEMENTED          0
#define ID_AA64PFR0_GIC_VAL_WITH_4_0               1
#define ID_AA64PFR0_GIC_VAL_WITH_4_1               3

#define ID_AA64PFR0_RAS_BIT_LEN                    4
#define ID_AA64PFR0_RAS_BIT_OFF                    28
#define ID_AA64PFR0_RAS_VAL_UNIMPLEMENTED          0
#define ID_AA64PFR0_RAS_VAL_IMPLEMENTED            1
#define ID_AA64PFR0_RAS_VAL_WITH_1_1               2

#define ID_AA64PFR0_SVE_BIT_LEN                    4
#define ID_AA64PFR0_SVE_BIT_OFF                    32
#define ID_AA64PFR0_SVE_VAL_UNIMPLEMENTED          0
#define ID_AA64PFR0_SVE_VAL_IMPLEMENTED            1

#define ID_AA64PFR0_SEL2_BIT_LEN                   4
#define ID_AA64PFR0_SEL2_BIT_OFF                   36
#define ID_AA64PFR0_SEL2_VAL_UNIMPLEMENTED         0
#define ID_AA64PFR0_SEL2_VAL_IMPLEMENTED           1

#define ID_AA64PFR0_MPAM_BIT_LEN                   4
#define ID_AA64PFR0_MPAM_BIT_OFF                   40

#define ID_AA64PFR0_AMU_BIT_LEN                    4
#define ID_AA64PFR0_AMU_BIT_OFF                    44
#define ID_AA64PFR0_AMU_VAL_UNIMPLEMENTED          0
#define ID_AA64PFR0_AMU_VAL_IMPLEMENTED            1
#define ID_AA64PFR0_AMU_VAL_WITH_1_1               2

#define ID_AA64PFR0_DIT_BIT_LEN                    4
#define ID_AA64PFR0_DIT_BIT_OFF                    48
#define ID_AA64PFR0_DIT_VAL_UNIMPLEMENTED          0
#define ID_AA64PFR0_DIT_VAL_IMPLEMENTED            1

#define ID_AA64PFR0_RME_BIT_LEN                    4
#define ID_AA64PFR0_RME_BIT_OFF                    52
#define ID_AA64PFR0_RME_VAL_UNIMPLEMENTED          0
#define ID_AA64PFR0_RME_VAL_IMPLEMENTED            1

#define ID_AA64PFR0_CSV2_BIT_LEN                   4
#define ID_AA64PFR0_CSV2_BIT_OFF                   56
#define ID_AA64PFR0_CSV2_UNIMPLEMENTED             0
#define ID_AA64PFR0_CSV2_WITH_1                    1
#define ID_AA64PFR0_CSV2_WITH_2                    2
#define ID_AA64PFR0_CSV2_WITH_3                    3

#define ID_AA64PFR0_CSV3_BIT_LEN                   4
#define ID_AA64PFR0_CSV3_BIT_OFF                   60
#define ID_AA64PFR0_CSV3_VAL_UNIMPLEMENTED         0
#define ID_AA64PFR0_CSV3_VAL_IMPLEMENTED           1
#endif
