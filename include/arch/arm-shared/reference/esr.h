/*
 *
 * Copyright (C) 2013-2023 Arm Limited or its affiliates. All rights reserved.
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * From Arm(C) Architecture Reference Manual for A-profile architecture
 * ARM DDI 0487J.a ID042523
 *
 */

#ifndef _ARM_REFERENCE_ESR_H
#define _ARM_REFERENCE_ESR_H
#include "defines.h"
#include "stdbool.h"
#include <stdint.h>
#ifndef _ASM_FILE
typedef enum esr_ec esr_ec;
typedef enum esr_iss_wfx_ti esr_iss_wfx_ti;
typedef enum esr_iss_ld64b_st64b esr_iss_ld64b_st64b;
typedef enum esr_iss_fpac_key_a_b esr_iss_fpac_key_a_b;
typedef enum esr_iss_fpac_key_ins_data esr_iss_fpac_key_ins_data;
typedef enum esr_iss_sme_smtc esr_iss_sme_smtc;
typedef enum esr_iss_ldc_stc_am esr_iss_ldc_stc_am;
typedef enum esr_iss_ldc_stc_offset esr_iss_ldc_stc_offset;
typedef enum esr_iss_direction esr_iss_direction;
typedef enum esr_iss_fsc esr_iss_fsc;
typedef enum esr_iss_abrt_set esr_iss_abrt_set;
typedef enum esr_iss_data_abrt_lst esr_iss_data_abrt_lst;
typedef enum esr_iss_data_abrt_sas esr_iss_data_abrt_sas;
typedef enum esr_iss_data_abrt_sf esr_iss_data_abrt_sf;
typedef enum esr_iss_serror_aet esr_iss_serror_aet;
typedef union esr_data esr_data;
typedef union esr_iss_data esr_iss_data;
typedef union esr_iss_wfx_data esr_iss_wfx_data;
typedef union esr_iss_mcr_mrc_data esr_iss_mcr_mrc_data;
typedef union esr_iss_mcrr_mrrc_data esr_iss_mcrr_mrrc_data;
typedef union esr_iss_ldc_stc_data esr_iss_ldc_stc_data;
typedef union esr_iss_cpacr_data esr_iss_cpacr_data;
typedef union esr_iss_ld64b_st64b_data esr_iss_ld64b_st64b_data;
typedef union esr_iss_bti_data esr_iss_bti_data;
typedef union esr_iss_fpac_data esr_iss_fpac_data;
typedef union esr_iss_svc_data esr_iss_svc_data;
typedef union esr_iss_msr_mrs_data esr_iss_msr_mrs_data;
typedef union esr_iss_msrr_mrrs_data esr_iss_msrr_mrrs_data;
typedef union esr_iss_tstart_data esr_iss_tstart_data;
typedef union esr_iss_sme_data esr_iss_sme_data;
typedef union esr_iss_ins_abrt_data esr_iss_ins_abrt_data;
typedef union esr_iss_data_abrt_data esr_iss_data_abrt_data;
typedef union esr_iss_mem_ops_data esr_iss_mem_ops_data;
typedef union esr_iss_trap_fpe_data esr_iss_trap_fpe_data;
typedef union esr_iss_serror_data esr_iss_serror_data;
typedef union esr_iss_break_dbg_data esr_iss_break_dbg_data;
typedef union esr_iss_soft_step_data esr_iss_soft_step_data;
typedef union esr_iss_watchpoint_data esr_iss_watchpoint_data;
typedef union esr_iss_breakpoint_data esr_iss_breakpoint_data;
typedef union esr_iss_eret_data esr_iss_eret_data;

enum esr_ec{
	// 0b000000 Unknown reason.
	ESR_EC_UNKNOWN            = 0x00,
	// 0b000001 Trapped WF* instruction execution.
	//          Conditional WF* instructions that fail their condition code
	//          check do not cause an exception.
	ESR_EC_TRAP_WFX           = 0x01,
	// 0b000011 Trapped MCR or MRC access with (coproc==0b1111) that is not
	//          reported using EC 0b000000
	ESR_EC_TRAP_MCR_MRC1      = 0x03,
	// 0b000100 Trapped MCRR or MRRC access with (coproc==0b1111) that is not
	//          reported using EC 0b000000
	ESR_EC_TRAP_MCRR_MRRC1    = 0x04,
	// 0b000101 Trapped MCR or MRC access with (coproc==0b1110)
	ESR_EC_TRAP_MCR_MRC0      = 0x05,
	// 0b000110 Trapped LDC or STC access
	//          The only architected uses of these instruction are:
	//          - An STC to write data to memory from DBGDTRRXint
	//          - An LDC to read data from memory to DBGDTRTXint
	ESR_EC_TRAP_LDC_STC       = 0x06,
	// 0b000111 Access to SME, SVE, Advanced SIMD or floating-point functionality trapped by
	//          CPACR_EL1.FPEN, CPTR_EL2.FPEN, CPTR_EL2.TFP, or CPTR_EL3.TFP control
	//          Excludes exceptions resulting from CPACR_EL1 when the value of HCR_EL2.TGE is
	//          1, or because SVE or Advanced SIMD and floating-point are not implemented. These
	//          are reported with EC value 0b000000
	ESR_EC_TRAP_CPACR         = 0x07,
	// 0b001000 Trapped VMRS access, from ID group trap, that is not reported using EC 0b000111.
	ESR_EC_TRAP_VMRS          = 0x08,
	// 0b001001 Trapped use of a Pointer authentication instruction because HCR_EL2.API == 0 || SCR_EL3.API == 0.
	ESR_EC_TRAP_PAUTH         = 0x09,
	// 0b001010 Trapped execution of an LD64B or ST64B* instruction
	ESR_EC_TRAP_LD64B_ST64B   = 0x0a,
	// 0b001100 Trapped MRRC access with (coproc==0b1110)
	ESR_EC_TRAP_MCRR_MRRC0    = 0x0c,
	// 0b001101 Branch Target Exception
	ESR_EC_BRANCH_TGT_IDENT   = 0x0d,
	// 0b001110 Illegal Execution state
	ESR_EC_ILL_EXEC_STATE     = 0x0e,
	// 0b010001 SVC instruction execution in AArch32 state
	ESR_EC_SVC_AARCH32        = 0x11,
	// 0b010010 HVC instruction execution in AArch32 state
	ESR_EC_HVC_AARCH32        = 0x12,
	// 0b010011 SMC instruction execution in AArch32 state
	ESR_EC_SMC_AARCH32        = 0x13,
	// 0b010101 SVC instruction execution in AArch64 state
	ESR_EC_SVC_AARCH64        = 0x15,
	// 0b010110 HVC instruction execution in AArch64 state
	ESR_EC_HVC_AARCH64        = 0x16,
	// 0b010111 SMC instruction execution in AArch64 state
	ESR_EC_SMC_AARCH64        = 0x17,
	// 0b011000 Trapped MSR, MRS or System instruction execution in AArch64 state, that is not
	//          reported using EC 0b000000, 0b000001, or 0b000111
	//          This includes all instructions that cause exceptions that are part of the encoding
	//          space defined in System instruction class encoding overview on page C5-731, except
	//          for those exceptions reported using EC values 0b000000, 0b000001, or 0b000111
	ESR_EC_TRAP_SYS_REG_INS   = 0x18,
	// 0b011001 Access to SVE functionality trapped as a result of CPACR_EL1.ZEN, CPTR_EL2.ZEN,
	//          CPTR_EL2.TZ, or CPTR_EL3.EZ, that is not reported using EC 0b000000
	ESR_EC_TRAP_SVE_ZEN       = 0x19,
	// 0b011010 Trapped ERET, ERETAA, or ERETAB instruction execution.
	ESR_EC_TRAP_ERET          = 0x1a,
	// 0b011011 Exception from an access to a TSTART instruction at EL0 when SCTLR_EL1.TME0
	//          == 0, EL0 when SCTLR_EL2.TME0 == 0, at EL1 when SCTLR_EL1.TME == 0, at
	//          EL2 when SCTLR_EL2.TME == 0 or at EL3 when SCTLR_EL3.TME == 0
	ESR_EC_TSTART             = 0x1b,
	// 0b011100 Exception from a Pointer Authentication instruction authentication failure
	ESR_EC_FPAC               = 0x1c,
	// 0b011101 Access to SME functionality trapped as a result of CPACR_EL1.SMEN,
	//          CPTR_EL2.SMEN, CPTR_EL2.TSM, CPTR_EL3.ESM, or an attempted execution of
	//          an instruction that is illegal because of the value of PSTATE.SM or
	//          PSTATE.ZA, that is not reported using EC 0b000000
	ESR_EC_TRAP_SME           = 0x1d,
	// 0b100000 Instruction Abort from a lower Exception level.
	//          Used for MMU faults generated by instruction accesses and synchronous External
	//          aborts, including synchronous parity or ECC errors. Not used for debug-related
	//          exceptions.
	ESR_EC_LOW_EL_INS_ABRT    = 0x20,
	// 0b100001 Instruction Abort taken without a change in Exception level.
	//          Used for MMU faults generated by instruction accesses and synchronous External
	//          aborts, including synchronous parity or ECC errors. Not used for debug-related
	//          exceptions
	ESR_EC_CUR_EL_INS_ABRT    = 0x21,
	// 0b100010 PC alignment fault exception
	ESR_EC_PC_ALIGN           = 0x22,
	// 0b100100 Data Abort exception from a lower Exception level.
	//          Used for MMU faults generated by data accesses, alignment faults other than those
	//          caused by Stack Pointer misalignment, and synchronous External aborts, including
	//          synchronous parity or ECC errors. Not used for debug-related exceptions.
	ESR_EC_LOW_EL_DATA_ABRT   = 0x24,
	// 0b100101 Data Abort exception taken without a change in Exception level.
	//          Used for MMU faults generated by data accesses, alignment faults other than those
	//          caused by Stack Pointer misalignment, and synchronous External aborts, including
	//          synchronous parity or ECC errors. Not used for debug-related exceptions.
	ESR_EC_CUR_EL_DATA_ABRT   = 0x25,
	// 0b100110 SP alignment fault exception
	ESR_EC_SP_ALIGN           = 0x26,
	// 0b100111 Memory Operation Exception
	ESR_EC_MEM_OPS            = 0x27,
	// 0b101000 Trapped floating-point exception taken from AArch32 state.
	//          This EC value is valid if the implementation supports trapping of floating-point
	//          exceptions, otherwise it is reserved. Whether a floating-point implementation supports
	//          trapping of floating-point exceptions is IMPLEMENTATION DEFINED
	ESR_EC_TRAP_FPE_AARCH32   = 0x28,
	// 0b101100 Trapped floating-point exception taken from AArch64 state.
	//          This EC value is valid if the implementation supports trapping of floating-point
	//          exceptions, otherwise it is reserved. Whether a floating-point implementation supports
	//          trapping of floating-point exceptions is IMPLEMENTATION DEFINED.
	ESR_EC_TRAP_FPE_AARCH64   = 0x2c,
	// 0b101111 SError exception
	ESR_EC_SERROR             = 0x2f,
	// 0b110000 Breakpoint exception from a lower Exception level
	ESR_EC_LOW_EL_BREAK       = 0x30,
	// 0b110001 Breakpoint exception taken without a change in Exception level
	ESR_EC_CUR_EL_BREAK       = 0x31,
	// 0b110010 Software Step exception from a lower Exception level
	ESR_EC_LOW_EL_STEP        = 0x32,
	// 0b110011 Software Step exception taken without a change in Exception level
	ESR_EC_CUR_EL_STEP        = 0x33,
	// 0b110100 Watchpoint exception from a lower Exception level
	ESR_EC_LOW_EL_WATCH       = 0x34,
	// 0b110101 Watchpoint exception taken without a change in Exception level
	ESR_EC_CUR_EL_WATCH       = 0x35,
	// 0b111000 BKPT instruction execution in AArch32 state
	ESR_EC_BRK_AARCH32        = 0x38,
	// 0b111010 Vector Catch exception from AArch32 state
	ESR_EC_VEC_AARCH32        = 0x3a,
	// 0b111100 BRK instruction execution in AArch64 state
	ESR_EC_BRK_AARCH64        = 0x3c,
};
enum esr_iss_wfx_ti{
	ESR_ISS_WFI_TI  = 0,
	ESR_ISS_WFE_TI  = 1,
	ESR_ISS_WFIT_TI = 2,
	ESR_ISS_WFET_TI = 3,
};
enum esr_iss_ld64b_st64b{
	ESR_ISS_ST64BV       = 0b0000000000000000000000000,
	ESR_ISS_ST64BV0      = 0b0000000000000000000000001,
	ESR_ISS_LD64B_ST64B  = 0b0000000000000000000000010,
};
enum esr_iss_fpac_key_a_b{
	ESR_ISS_FPAC_KEY_A = 0,
	ESR_ISS_FPAC_KEY_B = 1,
};
enum esr_iss_fpac_key_ins_data{
	ESR_ISS_FPAC_KEY_INS  = 0,
	ESR_ISS_FPAC_KEY_DATA = 1,
};
enum esr_iss_sme_smtc{
	ESR_ISS_SME_SMTC_CPACR_SMEN  = 0, // 0b000
	ESR_ISS_SME_SMTC_PSTATE_SM_1 = 1, // 0b001
	ESR_ISS_SME_SMTC_PSTATE_SM_0 = 2, // 0b010
	ESR_ISS_SME_SMTC_PSTATE_ZA_0 = 3, // 0b011
	ESR_ISS_SME_SMTC_SMCR_EZT0   = 4, // 0b100
};
enum esr_iss_ldc_stc_am{
	ESR_ISS_LDC_STC_AM_UNINDEXED    = 0, // 0b000 Immediate unindexed.
	ESR_ISS_LDC_STC_AM_POST_INDEXED = 1, // 0b001 Immediate post-indexed.
	ESR_ISS_LDC_STC_AM_OFFSET       = 2, // 0b010 Immediate offset.
	ESR_ISS_LDC_STC_AM_PRE_INDEXED  = 3, // 0b011 Immediate pre-indexed.
};
enum esr_iss_ldc_stc_offset{
	ESR_ISS_LDC_STC_OFFSET_SUBTRACT = 0, // 0b0 Subtract offset
	ESR_ISS_LDC_STC_OFFSET_ADD      = 1, // 0b1 Add offset
};
enum esr_iss_direction{
	ESR_ISS_DIR_WRITE = 0,
	ESR_ISS_DIR_READ  = 1,
};
enum esr_iss_fsc{
	ESR_ISS_FSC_ADDR_SIZE_L0    = 0b000000,
	ESR_ISS_FSC_ADDR_SIZE_L1    = 0b000001,
	ESR_ISS_FSC_ADDR_SIZE_L2    = 0b000010,
	ESR_ISS_FSC_ADDR_SIZE_L3    = 0b000011,
	ESR_ISS_FSC_TRANSLATE_L0    = 0b000100,
	ESR_ISS_FSC_TRANSLATE_L1    = 0b000101,
	ESR_ISS_FSC_TRANSLATE_L2    = 0b000110,
	ESR_ISS_FSC_TRANSLATE_L3    = 0b000111,
	ESR_ISS_FSC_ACCESS_FLAG_L0  = 0b001000,
	ESR_ISS_FSC_ACCESS_FLAG_L1  = 0b001001,
	ESR_ISS_FSC_ACCESS_FLAG_L2  = 0b001010,
	ESR_ISS_FSC_ACCESS_FLAG_L3  = 0b001011,
	ESR_ISS_FSC_PERMISSION_L0   = 0b001100,
	ESR_ISS_FSC_PERMISSION_L1   = 0b001101,
	ESR_ISS_FSC_PERMISSION_L2   = 0b001110,
	ESR_ISS_FSC_PERMISSION_L3   = 0b001111,
	ESR_ISS_FSC_ASYNC_SERR_INT  = 0b010001,
	ESR_ISS_FSC_SYNC_TAG_CHECK  = 0b010001,
	ESR_ISS_FSC_SYNC_EXTERN_NO  = 0b010000,
	ESR_ISS_FSC_SYNC_EXTERN_LN1 = 0b010011,
	ESR_ISS_FSC_SYNC_EXTERN_L0  = 0b010100,
	ESR_ISS_FSC_SYNC_EXTERN_L1  = 0b010101,
	ESR_ISS_FSC_SYNC_EXTERN_L2  = 0b010110,
	ESR_ISS_FSC_SYNC_EXTERN_L3  = 0b010111,
	ESR_ISS_FSC_SYNC_PARITY_NO  = 0b011000,
	ESR_ISS_FSC_SYNC_PARITY_LN1 = 0b011011,
	ESR_ISS_FSC_SYNC_PARITY_L0  = 0b011100,
	ESR_ISS_FSC_SYNC_PARITY_L1  = 0b011101,
	ESR_ISS_FSC_SYNC_PARITY_L2  = 0b011110,
	ESR_ISS_FSC_SYNC_PARITY_L3  = 0b011111,
	ESR_ISS_FSC_ALIGNMENT       = 0b100001,
	ESR_ISS_FSC_DEBUG_EVENT     = 0b100010,
	ESR_ISS_FSC_GRAN_PROT_LN1   = 0b100011,
	ESR_ISS_FSC_GRAN_PROT_L0    = 0b100100,
	ESR_ISS_FSC_GRAN_PROT_L1    = 0b100101,
	ESR_ISS_FSC_GRAN_PROT_L2    = 0b100110,
	ESR_ISS_FSC_GRAN_PROT_L3    = 0b100111,
	ESR_ISS_FSC_GRAN_PROT_NO    = 0b101000,
	ESR_ISS_FSC_ADDR_SIZE_LN1   = 0b101001,
	ESR_ISS_FSC_TRANSLATE_LN1   = 0b101011,
	ESR_ISS_FSC_TLB_CONFLICT    = 0b110000,
	ESR_ISS_FSC_ATOMIC_HW       = 0b110001,
	ESR_ISS_FSC_LOCK_DOWN       = 0b110100,
	ESR_ISS_FSC_EXCL_ATOMIC     = 0b110101,
};
enum esr_iss_abrt_set{
	ESR_ISS_ABRT_SET_RECOVERABLE   = 0b00,
	ESR_ISS_ABRT_SET_UNCONTAINABLE = 0b10,
	ESR_ISS_ABRT_SET_RESTARTABLE   = 0b11,
};
enum esr_iss_data_abrt_lst{
	ESR_ISS_DATA_LST_NOT_SPEC       = 0b00,
	ESR_ISS_DATA_LST_ST64BV         = 0b01,
	ESR_ISS_DATA_LST_LD64B_ST64B    = 0b10,
	ESR_ISS_DATA_LST_ST64BV0        = 0b11,
};
enum esr_iss_data_abrt_sas{
	ESR_ISS_DATA_SAS_8BIT   = 0b00,
	ESR_ISS_DATA_SAS_16BIT  = 0b01,
	ESR_ISS_DATA_SAS_32BIT  = 0b10,
	ESR_ISS_DATA_SAS_64BIT  = 0b11,
};
enum esr_iss_data_abrt_sf{
	ESR_ISS_DATA_SF_32BIT  = 0b00,
	ESR_ISS_DATA_SF_64BIT  = 0b01,
};
enum esr_iss_serror_aet{
	ESR_ISS_SERROR_AET_UNCONTAINABLE = 0b000,
	ESR_ISS_SERROR_AET_UNRECOVERABLE = 0b001,
	ESR_ISS_SERROR_AET_RESTARTABLE   = 0b010,
	ESR_ISS_SERROR_AET_RECOVERABLE   = 0b011,
	ESR_ISS_SERROR_AET_CORRECTED     = 0b110,
};
extern const char*arm_esr_ec_to_string(esr_ec ec,const char*def);
extern const char*arm_esr_iss_fsc_to_string(esr_iss_fsc fsc,const char*def);
#if \
	defined(HAVE_bool)&&\
	defined(HAVE_uint8_t)&&\
	defined(HAVE_uint16_t)&&\
	defined(HAVE_uint32_t)&&\
	defined(HAVE_uint64_t)&&\
	defined(cdecl_attr_packed)
/*
 * ISS encoding for an exception from a WF* instruction
 *   The following fields describe configuration settings for generating this exception:
 *   - SCTLR_EL1.{nTWE, nTWI}
 *   - HCR_EL2.{TWE, TWI}
 *   - SCR_EL3.{TWE, TWI}
 */
union esr_iss_wfx_data{
	struct{
		/*
		 * TI, bits [1:0]
		 *     Trapped instruction. Possible values of this bit are:
		 *     0b00 WFI trapped.
		 *     0b01 WFE trapped.
		 *     0b10 When FEAT_WFxT is implemented:
		 *          WFIT trapped.
		 *     0b11 When FEAT_WFxT is implemented:
		 *          WFET trapped.
		 *     When FEAT_WFxT is implemented, this is a two bit field as shown. Otherwise, bit[1] is RES0.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		esr_iss_wfx_ti TI:2;

		/*
		 * RV, bit [2]
		 *     When FEAT_WFxT is implemented:
		 *         Register field Valid.
		 *         If TI[1] == 1, then this field indicates whether RN holds a valid register number for the
		 *         register argument to the trapped WFET or WFIT instruction.
		 *         0b0 Register field invalid.
		 *         0b1 Register field valid.
		 *         If TI[1] == 0, then this field is RES0.
		 *         This field is set to 1 on a trap on WFET or WFIT.
		 *         The reset behavior of this field is:
		 *         - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 *     Otherwise:
		 *         Reserved, RES0.
		 */
		bool RV:1;

		/*
		 * Bits [4:3]
		 *     Reserved, RES0
		 */
		uint16_t:2;

		/*
		 * RN, bits [9:5]
		 *     When FEAT_WFxT is implemented:
		 *         Register Number. Indicates the register number supplied for a WFET or WFIT instruction.
		 *         The reset behavior of this field is:
		 *         - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 *     Otherwise:
		 *         Reserved, RES0.
		 */
		uint16_t RN:5;

		/*
		 * Bits [19:10]
		 *     Reserved, RES0.
		 */
		uint16_t:10;

		/*
		 * COND, bits [23:20]
		 *     For exceptions taken from AArch64, this field is set to 0b1110.
		 *     The condition code for the trapped instruction. This field is valid only for exceptions taken
		 *     from AArch32, and only when the value of CV is 1.
		 *     For exceptions taken from AArch32:
		 *     - When an A32 instruction is trapped, CV is set to 1 and:
		 *       - If the instruction is conditional, COND is set to the condition code field value from the
		 *       - instruction.
		 *       - If the instruction is unconditional, COND is set to 0b1110.
		 *     - A conditional A32 instruction that is known to pass its condition code check can be
		 *       presented either:
		 *       - With COND set to 0b1110, the value for unconditional.
		 *       - With the COND value held in the instruction.
		 *     - When a T32 instruction is trapped, it is IMPLEMENTATION DEFINED whether:
		 *       - CV is set to 0 and COND is set to an UNKNOWN value. Software must examine the
		 *         SPSR.IT field to determine the condition, if any, of the T32 instruction.
		 *       - CV is set to 1 and COND is set to the condition code for the condition that applied to
		 *         the instruction.
		 *     - For an implementation that, for both A32 and T32 instructions, takes an exception on a
		 *       trapped conditional instruction only if the instruction passes its condition code check, these
		 *       definitions mean that when CV is set to 1 it is IMPLEMENTATION DEFINED whether the COND
		 *       field is set to 0b1110, or to the value of any condition that applied to the instruction.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		uint16_t COND:4;

		/*
		 * CV, bit [24]
		 *     Condition code valid.
		 *     0b0 The COND field is not valid.
		 *     0b1 The COND field is valid.
		 *     For exceptions taken from AArch64, CV is set to 1.
		 *     For exceptions taken from AArch32:
		 *     - When an A32 instruction is trapped, CV is set to 1.
		 *     - When a T32 instruction is trapped, it is IMPLEMENTATION DEFINED whether CV is set to 1 or
		 *       set to 0. See the description of the COND field for more information.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		bool CV:1;
	}cdecl_attr_packed;
	uint32_t value:25;
}cdecl_attr_packed;
/*
 * ISS encoding for an exception from an MCR or MRC access
 *   The following fields describe configuration settings for generating exceptions that are reported using
 *   EC value 0b000011:
 *   - If FEAT_TIDCP1 is implemented, SCTLR_EL1.TIDCP, for EL0 accesses to IMPLEMENTATION DEFINED
 *     functionality using AArch32 state, MCR or MRC access (coproc == 0b1111) trapped to EL1.
 *   - CNTKCTL_EL1.{EL0PTEN, EL0VTEN, EL0PCTEN, EL0VCTEN}, for accesses to the Generic Timer
 *     Registers from EL0 using AArch32 state, MCR or MRC access (coproc == 0b1111) trapped to EL1 or EL2.
 *   - PMUSERENR_EL0.{ER, CR, SW, EN}, for accesses to Performance Monitor registers from EL0 using
 *     AArch32 state, MCR or MRC access (coproc == 0b1111) trapped to EL1 or EL2.
 *   - AMUSERENR_EL0.EN, for accesses to Activity Monitors registers from EL0 using AArch32 state, MCR
 *     or MRC access (coproc == 0b1111) trapped to EL1 or EL2.
 *   - HCR_EL2.{TRVM, TVM}, for accesses to virtual memory control registers from EL1 using AArch32 state,
 *     MCR or MRC access (coproc == 0b1111) trapped to EL2.
 *   - HCR_EL2.TTLB, for execution of TLB maintenance instructions at EL1 using AArch32 state, MCR or
 *     MRC access (coproc == 0b1111) trapped to EL2.
 *   - HCR_EL2.{TSW, TPC, TPU} for execution of cache maintenance instructions at EL0 and EL1 using
 *     AArch32 state, MCR or MRC access (coproc == 0b1111) trapped to EL2.
 *   - HCR_EL2.TACR, for accesses to the Auxiliary Control Register at EL1 using AArch32 state, MCR or MRC
 *     access (coproc == 0b1111) trapped to EL2.
 *   - HCR_EL2.TIDCP, for accesses to lockdown, DMA, and TCM operations at EL0 and EL1 using AArch32
 *     state, MCR or MRC access (coproc == 0b1111) trapped to EL2.
 *   - If FEAT_TIDCP1 is implemented, SCTLR_EL2.TIDCP, for EL0 accesses to IMPLEMENTATION DEFINED
 *     functionality using AArch32 state, MCR or MRC access (coproc == 0b1111) trapped to EL2.
 *   - HCR_EL2.{TID1, TID2, TID3}, for accesses to ID registers at EL0 and EL1 using AArch32 state, MCR or
 *     MRC access (coproc == 0b1111) trapped to EL2.
 *   - CPTR_EL2.TCPAC, for accesses to CPACR_EL1 or CPACR using AArch32 state, MCR or MRC access
 *     (coproc == 0b1111) trapped to EL2.
 *   - HSTR_EL2.T<n>, for accesses to System registers using AArch32 state, MCR or MRC access (coproc ==
 *     0b1111) trapped to EL2.
 *   - CNTHCTL_EL2.EL1PCEN, for accesses to the Generic Timer registers from EL0 and EL1 using AArch32
 *     state, MCR or MRC access (coproc == 0b1111) trapped to EL2.
 *   - MDCR_EL2.{TPM, TPMCR}, for accesses to Performance Monitor registers from EL0 and EL1 using
 *     AArch32 state, MCR or MRC access (coproc == 0b1111) trapped to EL2.
 *   - CPTR_EL2.TAM, for accesses to Activity Monitors registers from EL0 and EL1 using AArch32 state, MCR
 *     or MRC access (coproc == 0b1111) trapped to EL2.
 *   - CPTR_EL3.TCPAC, for accesses to CPACR from EL1 and EL2, and accesses to HCPTR from EL2 using
 *     AArch32 state, MCR or MRC access (coproc == 0b1111) trapped to EL3.
 *   - MDCR_EL3.TPM, for accesses to Performance Monitor registers from EL0, EL1 and EL2 using AArch32
 *     state, MCR or MRC access (coproc == 0b1111) trapped to EL3.
 *   - CPTR_EL3.TAM, for accesses to Activity Monitors registers from EL0, EL1 and EL2 using AArch32 state,
 *     MCR or MRC access (coproc == 0b1111) trapped to EL3.
 *   - If FEAT_FGT is implemented, MCR or MRC access to some registers at EL0, trapped to EL2.
 *   The following fields describe configuration settings for generating exceptions that are reported using
 *   EC value 0b000101:
 *   - CPACR_EL1.TTA for accesses to trace registers, MCR or MRC access (coproc == 0b1110) trapped to EL1
 *     or EL2.
 *   - MDSCR_EL1.TDCC, for accesses to the Debug Communications Channel (DCC) registers at EL0 and EL1
 *     using AArch32 state, MCR or MRC access (coproc == 0b1110) trapped to EL1 or EL2.
 *   - If FEAT_FGT is implemented, MDCR_EL2.TDCC for accesses to the DCC registers at EL0 and EL1 trapped
 *     to EL2, and MDCR_EL3.TDCC for accesses to the DCC registers at EL0, EL1, and EL2 trapped to EL3.
 *   - HCR_EL2.TID0, for accesses to the JIDR register in the ID group 0 at EL0 and EL1 using AArch32, MRC
 *     access (coproc == 0b1110) trapped to EL2.
 *   - CPTR_EL2.TTA, for accesses to trace registers using AArch32, MCR or MRC access (coproc == 0b1110)
 *     trapped to EL2.
 *   - MDCR_EL2.TDRA, for accesses to Debug ROM registers DBGDRAR and DBGDSAR using AArch32,
 *     MCR or MRC access (coproc == 0b1110) trapped to EL2.
 *   - MDCR_EL2.TDOSA, for accesses to powerdown debug registers, using AArch32 state, MCR or MRC
 *     access (coproc == 0b1110) trapped to EL2.
 *   - MDCR_EL2.TDA, for accesses to other debug registers, using AArch32 state, MCR or MRC access (coproc
 *     == 0b1110) trapped to EL2.
 *   - CPTR_EL3.TTA, for accesses to trace registers using AArch32, MCR or MRC access (coproc == 0b1110)
 *     trapped to EL3.
 *   - MDCR_EL3.TDOSA, for accesses to powerdown debug registers using AArch32, MCR or MRC access
 *     (coproc == 0b1110) trapped to EL3.
 *   - MDCR_EL3.TDA, for accesses to other debug registers, using AArch32, MCR or MRC access (coproc ==
 *     0b1110) trapped to EL3.
 *   The following fields describe configuration settings for generating exceptions that are reported using
 *   EC value 0b001000:
 *   - HCR_EL2.TID0, for accesses to the FPSID register in ID group 0 at EL1 using AArch32 state, VMRS access
 *     trapped to EL2.
 *   - HCR_EL2.TID3, for accesses to registers in ID group 3 including MVFR0, MVFR1 and MVFR2, VMRS
 *     access trapped to EL2.
 */
union esr_iss_mcr_mrc_data{
	struct{
		/*
		 * Direction, bit [0]
		 *     Indicates the direction of the trapped instruction.
		 *     0b0 Write to System register space. MCR instruction.
		 *     0b1 Read from System register space. MRC or VMRS instruction.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		esr_iss_direction Direction:1;

		/*
		 * CRm, bits [4:1]
		 *    The CRm value from the issued instruction.
		 *    For a trapped VMRS access, holds the value 0b0000.
		 *    The reset behavior of this field is:
		 *    - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		uint16_t CRm:4;

		/*
		 * Rt, bits [9:5]
		 *     The Rt value from the issued instruction, the general-purpose register used for the transfer.
		 *     If the Rt value is not 0b1111, then the reported value gives the AArch64 view of the register.
		 *     Otherwise, if the Rt value is 0b1111:
		 *     - If the instruction that generated the exception is not UNPREDICTABLE, then the register
		 *       specifier takes the value 0b11111.
		 *     - If the instruction that generated the exception is UNPREDICTABLE, then the register specifier
		 *       takes an UNKNOWN value, which is restricted to either:
		 *       - The AArch64 view of one of the registers that could have been used in AArch32 state
		 *         at the Exception level that the instruction was executed at.
		 *       - The value 0b11111.
		 *     See Mapping of the general-purpose registers between the Execution states on page D1-5403.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		uint16_t Rt:5;

		/*
		 * CRn, bits [13:10]
		 *    The CRn value from the issued instruction.
		 *    For a trapped VMRS access, holds the reg field from the VMRS instruction encoding.
		 *    The reset behavior of this field is:
		 *    - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		uint16_t CRn:4;

		/*
		 * Opc1, bits [16:14]
		 *    The Opc1 value from the issued instruction.
		 *    For a trapped VMRS access, holds the value 0b111.
		 *    The reset behavior of this field is:
		 *    - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		uint16_t Opc1:3;

		/*
		 * Opc2, bits [19:17]
		 *    The Opc2 value from the issued instruction.
		 *    For a trapped VMRS access, holds the value 0b000.
		 *    The reset behavior of this field is:
		 *    - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		uint16_t Opc2:3;

		/*
		 * COND, bits [23:20]
		 *     For exceptions taken from AArch64, this field is set to 0b1110.
		 *     The condition code for the trapped instruction. This field is valid only for exceptions taken
		 *     from AArch32, and only when the value of CV is 1.
		 *     For exceptions taken from AArch32:
		 *     - When an A32 instruction is trapped, CV is set to 1 and:
		 *       - If the instruction is conditional, COND is set to the condition code field value from the
		 *       - instruction.
		 *       - If the instruction is unconditional, COND is set to 0b1110.
		 *     - A conditional A32 instruction that is known to pass its condition code check can be
		 *       presented either:
		 *       - With COND set to 0b1110, the value for unconditional.
		 *       - With the COND value held in the instruction.
		 *     - When a T32 instruction is trapped, it is IMPLEMENTATION DEFINED whether:
		 *       - CV is set to 0 and COND is set to an UNKNOWN value. Software must examine the
		 *         SPSR.IT field to determine the condition, if any, of the T32 instruction.
		 *       - CV is set to 1 and COND is set to the condition code for the condition that applied to
		 *         the instruction.
		 *     - For an implementation that, for both A32 and T32 instructions, takes an exception on a
		 *       trapped conditional instruction only if the instruction passes its condition code check, these
		 *       definitions mean that when CV is set to 1 it is IMPLEMENTATION DEFINED whether the COND
		 *       field is set to 0b1110, or to the value of any condition that applied to the instruction.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		uint16_t COND:4;

		/*
		 * CV, bit [24]
		 *     Condition code valid.
		 *     0b0 The COND field is not valid.
		 *     0b1 The COND field is valid.
		 *     For exceptions taken from AArch64, CV is set to 1.
		 *     For exceptions taken from AArch32:
		 *     - When an A32 instruction is trapped, CV is set to 1.
		 *     - When a T32 instruction is trapped, it is IMPLEMENTATION DEFINED whether CV is set to 1 or
		 *       set to 0. See the description of the COND field for more information.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		bool CV:1;
	}cdecl_attr_packed;
	uint32_t value:25;
}cdecl_attr_packed;
/*
 * ISS encoding for an exception from an MCRR or MRRC access
 *   The following fields describe configuration settings for generating exceptions that are reported using
 *   EC value 0b000100:
 *   - CNTKCTL_EL1.{EL0PTEN, EL0VTEN, EL0PCTEN, EL0VCTEN}, for accesses to the Generic Timer Registers
 *     from EL0 using AArch32 state, MCRR or MRRC access (coproc == 0b1111) trapped to EL1 or EL2.
 *   - PMUSERENR_EL0.{CR, EN}, for accesses to Performance Monitor registers from EL0 using AArch32
 *     state, MCRR or MRRC access (coproc == 0b1111) trapped to EL1 or EL2.
 *   - AMUSERENR_EL0.{EN}, for accesses to Activity Monitors registers AMEVCNTR0<n> and
 *     AMEVCNTR1<n> from EL0 using AArch32 state, MCRR or MRRC access (coproc == 0b1111) trapped to
 *     EL1 or EL2.
 *   - HCR_EL2.{TRVM, TVM}, for accesses to virtual memory control registers from EL1 using AArch32 state,
 *     MCRR or MRRC access (coproc == 0b1111) trapped to EL2.
 *   - HSTR_EL2.T<n>, for accesses to System registers using AArch32 state, MCRR or MRRC access (coproc
 *     == 0b1111) trapped to EL2.
 *   - CNTHCTL_EL2.{EL1PCEN, EL1PCTEN}, for accesses to the Generic Timer registers from EL0 and EL1
 *     using AArch32 state, MCRR or MRRC access (coproc == 0b1111) trapped to EL2.
 *   - MDCR_EL2.{TPM, TPMCR}, for accesses to Performance Monitor registers from EL0 and EL1 using
 *     AArch32 state, MCRR or MRRC access (coproc == 0b1111) trapped to EL2.
 *   - CPTR_EL2.TAM, for accesses to Activity Monitors registers AMEVCNTR0<n> and AMEVCNTR1<n>
 *     from EL0 and EL1 using AArch32 state, MCRR or MRRC access (coproc == 0b1111) trapped to EL2.
 *   - MDCR_EL3.TPM, for accesses to Performance Monitor registers from EL0, EL1 and EL2 using AArch32
 *     state, MCRR or MRRC access (coproc == 0b1111) trapped to EL3.
 *   - CPTR_EL3.TAM, for accesses to Activity Monitors registers from EL0, EL1 and EL2 using AArch32 state,
 *     MCRR or MRRC access (coproc == 0b1111) trapped to EL3.
 *   - If FEAT_FGT is implemented, HDFGRTR_EL2.PMCCNTR_EL0 for MRRC access and
 *     HDFGWTR_EL2.PMCCNTR_EL0 for MCRR access to PMCCNTR at EL0, trapped to EL2.
 *   The following fields describe configuration settings for generating exceptions that are reported using
 *   EC value 0b001100:
 *   - MDSCR_EL1.TDCC, for accesses to the Debug ROM registers DBGDSAR and DBGDRAR at EL0 using
 *     AArch32 state, MCRR or MRRC access (coproc == 0b1110) trapped to EL1 or EL2.
 *   - MDCR_EL2.TDRA, for accesses to Debug ROM registers DBGDRAR and DBGDSAR using AArch32,
 *     MCRR or MRRC access (coproc == 0b1110) trapped to EL2.
 *   - MDCR_EL3.TDA, for accesses to debug registers, using AArch32, MCRR or MRRC access
 *     (coproc == 0b1110) trapped to EL3.
 *   - CPACR_EL1.TTA for accesses to trace registers using AArch32, MCRR or MRRC access
 *     (coproc == 0b1110) trapped to EL1 or EL2.
 *   - CPTR_EL2.TTA, for accesses to trace registers using AArch32, MCRR or MRRC access
 *     (coproc == 0b1110) trapped to EL2.
 *   - CPTR_EL3.TTA, for accesses to trace registers using AArch32, MCRR or MRRC access
 *     (coproc == 0b1110) trapped to EL3.
 *   ----Note----
 *   If the Armv8-A architecture is implemented with an ETMv4 implementation, MCRR and MRRC accesses to trace
 *   registers are UNDEFINED and the resulting exception is higher priority than an exception due to these traps.
 *   ------------
 */
union esr_iss_mcrr_mrrc_data{
	struct{
		/*
		 * Direction, bit [0]
		 *     Indicates the direction of the trapped instruction.
		 *     0b0 Write to System register space. MCRR instruction.
		 *     0b1 Read from System register space. MRRC instruction.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		esr_iss_direction Direction:1;

		/*
		 * CRm, bits [4:1]
		 *    The CRm value from the issued instruction.
		 *    The reset behavior of this field is:
		 *    - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		uint16_t CRm:4;

		/*
		 * Rt, bits [9:5]
		 *     The Rt value from the issued instruction, the general-purpose register used for the transfer.
		 *     If the Rt value is not 0b1111, then the reported value gives the AArch64 view of the register.
		 *     Otherwise, if the Rt value is 0b1111:
		 *     - If the instruction that generated the exception is not UNPREDICTABLE, then the register
		 *       specifier takes the value 0b11111.
		 *     - If the instruction that generated the exception is UNPREDICTABLE, then the register specifier
		 *       takes an UNKNOWN value, which is restricted to either:
		 *       - The AArch64 view of one of the registers that could have been used in AArch32 state
		 *         at the Exception level that the instruction was executed at.
		 *       - The value 0b11111.
		 *     See Mapping of the general-purpose registers between the Execution states on page D1-5403.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		uint16_t Rt:5;

		/*
		 * Rt2, bits [14:10]
		 *     The Rt2 value from the issued instruction, the general-purpose register used for the transfer.
		 *     If the Rt2 value is not 0b1111, then the reported value gives the AArch64 view of the register.
		 *     Otherwise, if the Rt2 value is 0b1111:
		 *     - If the instruction that generated the exception is not UNPREDICTABLE, then the register
		 *       specifier takes the value 0b11111.
		 *     - If the instruction that generated the exception is UNPREDICTABLE, then the register specifier
		 *       takes an UNKNOWN value, which is restricted to either:
		 *       - The AArch64 view of one of the registers that could have been used in AArch32 state
		 *         at the Exception level that the instruction was executed at.
		 *       - The value 0b11111.
		 *     See Mapping of the general-purpose registers between the Execution states on page D1-5403.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		uint16_t Rt2:5;

		/*
		 * Bit [15]
		 *     Reserved, RES0.
		 */
		uint16_t:1;

		/*
		 * Opc1, bits [19:16]
		 *    The Opc1 value from the issued instruction.
		 *    The reset behavior of this field is:
		 *    - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		uint16_t Opc1:4;

		/*
		 * COND, bits [23:20]
		 *     For exceptions taken from AArch64, this field is set to 0b1110.
		 *     The condition code for the trapped instruction. This field is valid only for exceptions taken
		 *     from AArch32, and only when the value of CV is 1.
		 *     For exceptions taken from AArch32:
		 *     - When an A32 instruction is trapped, CV is set to 1 and:
		 *       - If the instruction is conditional, COND is set to the condition code field value from the
		 *       - instruction.
		 *       - If the instruction is unconditional, COND is set to 0b1110.
		 *     - A conditional A32 instruction that is known to pass its condition code check can be
		 *       presented either:
		 *       - With COND set to 0b1110, the value for unconditional.
		 *       - With the COND value held in the instruction.
		 *     - When a T32 instruction is trapped, it is IMPLEMENTATION DEFINED whether:
		 *       - CV is set to 0 and COND is set to an UNKNOWN value. Software must examine the
		 *         SPSR.IT field to determine the condition, if any, of the T32 instruction.
		 *       - CV is set to 1 and COND is set to the condition code for the condition that applied to
		 *         the instruction.
		 *     - For an implementation that, for both A32 and T32 instructions, takes an exception on a
		 *       trapped conditional instruction only if the instruction passes its condition code check, these
		 *       definitions mean that when CV is set to 1 it is IMPLEMENTATION DEFINED whether the COND
		 *       field is set to 0b1110, or to the value of any condition that applied to the instruction.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		uint16_t COND:4;

		/*
		 * CV, bit [24]
		 *     Condition code valid.
		 *     0b0 The COND field is not valid.
		 *     0b1 The COND field is valid.
		 *     For exceptions taken from AArch64, CV is set to 1.
		 *     For exceptions taken from AArch32:
		 *     - When an A32 instruction is trapped, CV is set to 1.
		 *     - When a T32 instruction is trapped, it is IMPLEMENTATION DEFINED whether CV is set to 1 or
		 *       set to 0. See the description of the COND field for more information.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		bool CV:1;
	}cdecl_attr_packed;
	uint32_t value:25;
}cdecl_attr_packed;
/*
 * ISS encoding for an exception from an LDC or STC instruction
 *   The following fields describe the configuration settings for the traps that are reported using
 *   EC value 0b000110:
 *   - MDSCR_EL1.TDCC, for accesses using AArch32 state, LDC access to DBGDTRTXint or STC access to
 *     DBGDTRRXint trapped to EL1 or EL2.
 *   - MDCR_EL2.TDA, for accesses using AArch32 state, LDC access to DBGDTRTXint or STC access to
 *     DBGDTRRXint MCR or MRC access trapped to EL2.
 *   - MDCR_EL3.TDA, for accesses using AArch32 state, LDC access to DBGDTRTXint or STC access to
 *     DBGDTRRXint MCR or MRC access trapped to EL3.
 *   - If FEAT_FGT is implemented, MDCR_EL2.TDCC for LDC and STC accesses to the DCC registers at EL0
 *     and EL1 trapped to EL2, and MDCR_EL3.TDCC for accesses to the DCC registers at EL0, EL1, and EL2
 *     trapped to EL3.
 */
union esr_iss_ldc_stc_data{
	struct{
		/*
		 * Direction, bit [0]
		 *     Indicates the direction of the trapped instruction.
		 *     0b0 Write to memory. STC instruction.
		 *     0b1 Read from memory. LDC instruction.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		esr_iss_direction Direction:1;

		/*
		 * AM, bits [3:1]
		 *     Addressing mode. The permitted values of this field are:
		 *     0b000 Immediate unindexed.
		 *     0b001 Immediate post-indexed.
		 *     0b010 Immediate offset.
		 *     0b011 Immediate pre-indexed.
		 *     0b100 For a trapped STC instruction or a trapped T32 LDC instruction this encoding is reserved.
		 *     0b110 For a trapped STC instruction, this encoding is reserved.
		 *     The values 0b101 and 0b111 are reserved. The effect of programming this field to a reserved value
		 *     is that behavior is CONSTRAINED UNPREDICTABLE, as described in Reserved values in System and
		 *     memory-mapped registers and translation table entries on page K1-12589.
		 *     Bit [2] in this subfield indicates the instruction form, immediate or literal.
		 *     Bits [1:0] in this subfield correspond to the bits {P, W} in the instruction encoding.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		esr_iss_ldc_stc_am AM:3;

		/*
		 * Offset, bit [4]
		 *     Indicates whether the offset is added or subtracted:
		 *     0b0 Subtract offset.
		 *     0b1 Add offset.
		 *     This bit corresponds to the U bit in the instruction encoding.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		esr_iss_ldc_stc_offset Offset:1;

		/*
		 * Rn, bits [9:5]
		 *     The Rn value from the issued instruction, the general-purpose register used for the transfer.
		 *     If the Rn value is not 0b1111, then the reported value gives the AArch64 view of the register.
		 *     Otherwise, if the Rn value is 0b1111:
		 *     - If the instruction that generated the exception is not UNPREDICTABLE, then the register
		 *       specifier takes the value 0b11111.
		 *     - If the instruction that generated the exception is UNPREDICTABLE, then the register specifier
		 *       takes an UNKNOWN value, which is restricted to either:
		 *       - The AArch64 view of one of the registers that could have been used in AArch32 state
		 *         at the Exception level that the instruction was executed at.
		 *       - The value 0b11111.
		 *     See Mapping of the general-purpose registers between the Execution states on page D1-5403.
		 *     This field is valid only when AM[2] is 0, indicating an immediate form of the LDC or STC
		 *     instruction. When AM[2] is 1, indicating a literal form of the LDC or STC instruction, this field is
		 *     UNKNOWN.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		uint16_t Rn:5;

		/*
		 * Bits [11:10]
		 *     Reserved, RES0.
		 */
		uint16_t:2;

		/*
		 * imm8, bits [19:12]
		 *     The immediate value from the issued instruction.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		uint16_t imm8:8;

		/*
		 * COND, bits [23:20]
		 *     For exceptions taken from AArch64, this field is set to 0b1110.
		 *     The condition code for the trapped instruction. This field is valid only for exceptions taken
		 *     from AArch32, and only when the value of CV is 1.
		 *     For exceptions taken from AArch32:
		 *     - When an A32 instruction is trapped, CV is set to 1 and:
		 *       - If the instruction is conditional, COND is set to the condition code field value from the
		 *       - instruction.
		 *       - If the instruction is unconditional, COND is set to 0b1110.
		 *     - A conditional A32 instruction that is known to pass its condition code check can be
		 *       presented either:
		 *       - With COND set to 0b1110, the value for unconditional.
		 *       - With the COND value held in the instruction.
		 *     - When a T32 instruction is trapped, it is IMPLEMENTATION DEFINED whether:
		 *       - CV is set to 0 and COND is set to an UNKNOWN value. Software must examine the
		 *         SPSR.IT field to determine the condition, if any, of the T32 instruction.
		 *       - CV is set to 1 and COND is set to the condition code for the condition that applied to
		 *         the instruction.
		 *     - For an implementation that, for both A32 and T32 instructions, takes an exception on a
		 *       trapped conditional instruction only if the instruction passes its condition code check, these
		 *       definitions mean that when CV is set to 1 it is IMPLEMENTATION DEFINED whether the COND
		 *       field is set to 0b1110, or to the value of any condition that applied to the instruction.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		uint16_t COND:4;

		/*
		 * CV, bit [24]
		 *     Condition code valid.
		 *     0b0 The COND field is not valid.
		 *     0b1 The COND field is valid.
		 *     For exceptions taken from AArch64, CV is set to 1.
		 *     For exceptions taken from AArch32:
		 *     - When an A32 instruction is trapped, CV is set to 1.
		 *     - When a T32 instruction is trapped, it is IMPLEMENTATION DEFINED whether CV is set to 1 or
		 *       set to 0. See the description of the COND field for more information.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		bool CV:1;
	}cdecl_attr_packed;
	uint32_t value:25;
}cdecl_attr_packed;
/*
 * ISS encoding for an exception from an access to SVE, Advanced SIMD or floating-point
 * functionality, resulting from the FPEN and TFP traps
 *   The accesses covered by this trap include:
 *   - Execution of SVE or Advanced SIMD and floating-point instructions.
 *   - Accesses to the Advanced SIMD and floating-point System registers.
 *   - Execution of SME instructions.
 *   For an implementation that does not include either SVE or support for Advanced SIMD and floating-point,
 *   the exception is reported using the EC value 0b000000.
 *   The following fields describe the configuration settings for the traps that are reported using
 *   EC value 0b000111:
 *   - CPACR_EL1.FPEN, for accesses to SIMD and floating-point registers trapped to EL1.
 *   - CPTR_EL2.FPEN and CPTR_EL2.TFP, for accesses to SIMD and floating-point registers trapped to EL2.
 *   - CPTR_EL3.TFP, for accesses to SIMD and floating-point registers trapped to EL3.
 */
union esr_iss_cpacr_data{
	struct{
		/*
		 * Bits [19:0]
		 *     Reserved, RES0.
		 */
		uint32_t:20;

		/*
		 * COND, bits [23:20]
		 *     For exceptions taken from AArch64, this field is set to 0b1110.
		 *     The condition code for the trapped instruction. This field is valid only for exceptions taken
		 *     from AArch32, and only when the value of CV is 1.
		 *     For exceptions taken from AArch32:
		 *     - When an A32 instruction is trapped, CV is set to 1 and:
		 *       - If the instruction is conditional, COND is set to the condition code field value from the
		 *       - instruction.
		 *       - If the instruction is unconditional, COND is set to 0b1110.
		 *     - A conditional A32 instruction that is known to pass its condition code check can be
		 *       presented either:
		 *       - With COND set to 0b1110, the value for unconditional.
		 *       - With the COND value held in the instruction.
		 *     - When a T32 instruction is trapped, it is IMPLEMENTATION DEFINED whether:
		 *       - CV is set to 0 and COND is set to an UNKNOWN value. Software must examine the
		 *         SPSR.IT field to determine the condition, if any, of the T32 instruction.
		 *       - CV is set to 1 and COND is set to the condition code for the condition that applied to
		 *         the instruction.
		 *     - For an implementation that, for both A32 and T32 instructions, takes an exception on a
		 *       trapped conditional instruction only if the instruction passes its condition code check, these
		 *       definitions mean that when CV is set to 1 it is IMPLEMENTATION DEFINED whether the COND
		 *       field is set to 0b1110, or to the value of any condition that applied to the instruction.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		uint16_t COND:4;

		/*
		 * CV, bit [24]
		 *     Condition code valid.
		 *     0b0 The COND field is not valid.
		 *     0b1 The COND field is valid.
		 *     For exceptions taken from AArch64, CV is set to 1.
		 *     For exceptions taken from AArch32:
		 *     - When an A32 instruction is trapped, CV is set to 1.
		 *     - When a T32 instruction is trapped, it is IMPLEMENTATION DEFINED whether CV is set to 1 or
		 *       set to 0. See the description of the COND field for more information.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		bool CV:1;
	}cdecl_attr_packed;
	uint32_t value:25;
}cdecl_attr_packed;
/*
 * ISS encoding for an exception from an LD64B or ST64B* instruction
 */
union esr_iss_ld64b_st64b_data{
	struct{
		/*
		 * ISS, bits [24:0]
		 *     0b0000 When FEAT_LS64_V is implemented:
		 *            ST64BV instruction trapped.
		 *     0b0001 When FEAT_LS64_ACCDATA is implemented:
		 *            ST64BV0 instruction trapped.
		 *     0b0010 When FEAT_LS64 is implemented:
		 *            LD64B or ST64B instruction trapped.
		 *     All other values are reserved.
		 */
		esr_iss_ld64b_st64b ISS:25;
	}cdecl_attr_packed;
	uint32_t value:25;
}cdecl_attr_packed;
union esr_iss_bti_data{
	struct{
		uint16_t BTYPE:2;
		uint32_t:23;
	}cdecl_attr_packed;
	uint32_t value:25;
}cdecl_attr_packed;
union esr_iss_fpac_data{
	struct{
		esr_iss_fpac_key_a_b key_a_b:1;
		esr_iss_fpac_key_ins_data key_ins_data:1;
		uint32_t:23;
	}cdecl_attr_packed;
	uint32_t value:25;
}cdecl_attr_packed;
/*
 * ISS encoding for an exception from HVC or SVC instruction execution
 *   In AArch32 state, the HVC instruction is unconditional, and a conditional SVC instruction generates an exception
 *   only if it passes its condition code check. Therefore, the syndrome information for these exceptions does not
 *   require conditionality information.
 *   For T32 and A32 instructions, see SVC and HVC.
 *   For A64 instructions, see SVC and HVC.
 *   If FEAT_FGT is implemented, HFGITR_EL2.{SVC_EL1, SVC_EL0} control fine-grained traps on SVC execution.
 */
union esr_iss_svc_data{
	struct{
		/*
		 * imm16, bits [15:0]
		 *     The value of the immediate field from the HVC or SVC instruction.
		 *     For an HVC instruction, and for an A64 SVC instruction, this is the value of the imm16 field of
		 *     the issued instruction.
		 *     For an A32 or T32 SVC instruction:
		 *     - If the instruction is unconditional, then:
		 *       - For T32 instruction, this field is zero-extended from the imm8 field of the instruction.
		 *       - For A32 instruction, this field is the bottom 16 bits of the imm24 field of the instruction.
		 *     - If the instruction is conditional, this field is UNKNOWN.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		uint16_t imm16:16;

		/*
		 * Bits [24:16]
		 *     Reserved, RES0.
		 */
		uint32_t:9;
	}cdecl_attr_packed;
	uint32_t value:25;
}cdecl_attr_packed;
/*
 * ISS encoding for an exception from MSR, MRS, or System instruction execution in AArch64 state
 *   For exceptions caused by System instructions, see System instructions on page C4-625 for the encoding values
 *   returned by an instruction.
 *     The following fields describe configuration settings for generating the exception that is reported using
 *     EC value 0b011000:
 *     - If FEAT_TIDCP1 is implemented, SCTLR_EL1.TIDCP, for EL0 accesses to IMPLEMENTATION DEFINED
 *       functionality using AArch64 state, MSR or MRS access trapped to EL1.
 *     - SCTLR_EL1.UCI, for execution of cache maintenance instructions using AArch64 state, MSR or MRS
 *       access trapped to EL1 or EL2.
 *     - SCTLR_EL1.UCT, for accesses to CTR_EL0 using AArch64 state, MSR or MRS access trapped to EL1 or EL2.
 *     - SCTLR_EL1.DZE, for execution of DC ZVA instructions using AArch64 state, MSR or MRS access trapped
 *       to EL1 or EL2.
 *     - SCTLR_EL1.UMA, for accesses to the PSTATE interrupt masks using AArch64 state, MSR or MRS access
 *       trapped to EL1 or EL2.
 *     - CPACR_EL1.TTA, for accesses to the trace registers using AArch64 state, MSR or MRS access trapped to EL1 or EL2.
 *     - MDSCR_EL1.TDCC, for accesses to the Debug Communications Channel (DCC) registers using AArch64
 *       state, MSR or MRS access trapped to EL1 or EL2.
 *     - If FEAT_FGT is implemented, MDCR_EL2.TDCC for accesses to the DCC registers at EL0 and EL1 trapped
 *       to EL2, and MDCR_EL3.TDCC for accesses to the DCC registers at EL0, EL1, and EL2 trapped to EL3.
 *     - CNTKCTL_EL1.{EL0PTEN, EL0VTEN, EL0PCTEN, EL0VCTEN} accesses to the Generic Timer
 *       registers using AArch64 state, MSR or MRS access trapped to EL1 or EL2.
 *     - PMUSERENR_EL0.{ER, CR, SW, EN}, for accesses to the Performance Monitor registers using AArch64
 *       state, MSR or MRS access trapped to EL1 or EL2.
 *     - AMUSERENR_EL0.EN, for accesses to Activity Monitors registers using AArch64 state, MSR or MRS
 *       access trapped to EL1 or EL2.
 *     - HCR_EL2.{TRVM, TVM}, for accesses to virtual memory control registers using AArch64 state, MSR or
 *       MRS access trapped to EL2.
 *     - HCR_EL2.TDZ, for execution of DC ZVA instructions using AArch64 state, MSR or MRS access trapped to EL2.
 *     - HCR_EL2.TTLB, for execution of TLB maintenance instructions using AArch64 state, MSR or MRS access
 *       trapped to EL2.
 *     - HCR_EL2.{TSW, TPC, TPU}, for execution of cache maintenance instructions using AArch64 state, MSR
 *       or MRS access trapped to EL2.
 *     - HCR_EL2.TACR, for accesses to the Auxiliary Control Register, ACTLR_EL1, using AArch64 state, MSR
 *       or MRS access trapped to EL2.
 *     - HCR_EL2.TIDCP, for accesses to lockdown, DMA, and TCM operations using AArch64 state, MSR or
 *       MRS access trapped to EL2.
 *     - If FEAT_TIDCP1 is implemented, SCTLR_EL2.TIDCP, for EL0 accesses to IMPLEMENTATION DEFINED
 *       functionality using AArch64 state, MSR or MRS access trapped to EL2.
 *     - HCR_EL2.{TID1, TID2, TID3}, for accesses to ID group 1, ID group 2 or ID group 3 registers, using
 *       AArch64 state, MSR or MRS access trapped to EL2.
 *     - CPTR_EL2.TCPAC, for accesses to CPACR_EL1, using AArch64 state, MSR or MRS access trapped to EL2.
 *     - CPTR_EL2.TTA, for accesses to the trace registers, using AArch64 state, MSR or MRS access trapped to EL2.
 *     - MDCR_EL2.TTRF, for accesses to the trace filter control register, TRFCR_EL1, using AArch64 state, MSR
 *       or MRS access trapped to EL2.
 *     - MDCR_EL2.TDRA, for accesses to Debug ROM registers, using AArch64 state, MSR or MRS access trapped to EL2.
 *     - MDCR_EL2.TDOSA, for accesses to powerdown debug registers using AArch64 state, MSR or MRS access trapped to EL2.
 *     - CNTHCTL_EL2.{EL1PCEN, EL1PCTEN}, for accesses to the Generic Timer registers using AArch64
 *       state, MSR or MRS access trapped to EL2.
 *     - MDCR_EL2.TDA, for accesses to debug registers using AArch64 state, MSR or MRS access trapped to EL2.
 *     - MDCR_EL2.{TPM, TPMCR}, for accesses to Performance Monitor registers, using AArch64 state, MSR or
 *       MRS access trapped to EL2.
 *     - CPTR_EL2.TAM, for accesses to Activity Monitors registers, using AArch64 state, MSR or MRS access
 *       trapped to EL2.
 *     - HCR_EL2.APK, for accesses to Pointer authentication key registers. using AArch64 state, MSR or MRS
 *       access trapped to EL2.
 *     - HCR_EL2.{NV, NV1}, for Nested virtualization register access, using AArch64 state, MSR or MRS access,
 *       trapped to EL2.
 *     - HCR_EL2.AT, for execution of AT S1E* instructions, using AArch64 state, MSR or MRS access, trapped to EL2.
 *     - HCR_EL2.{TERR, FIEN}, for accesses to RAS registers, using AArch64 state, MSR or MRS access,
 *       trapped to EL2.
 *     - SCR_EL3.APK, for accesses to Pointer authentication key registers, using AArch64 state, MSR or MRS
 *       access trapped to EL3.
 *     - SCR_EL3.ST, for accesses to the Counter-timer Physical Secure timer registers, using AArch64 state, MSR
 *       or MRS access trapped to EL3.
 *     - SCR_EL3.{TERR, FIEN}, for accesses to RAS registers, using AArch64 state, MSR or MRS access trapped to EL3.
 *     - CPTR_EL3.TCPAC, for accesses to CPTR_EL2 and CPACR_EL1 using AArch64 state, MSR or MRS
 *       access trapped to EL3.
 *     - CPTR_EL3.TTA, for accesses to the trace registers, using AArch64 state, MSR or MRS access trapped to EL3.
 *     - MDCR_EL3.TTRF, for accesses to the trace filter control registers, TRFCR_EL1 and TRFCR_EL2, using
 *       AArch64 state, MSR or MRS access trapped to EL3.
 *     - MDCR_EL3.TDA, for accesses to debug registers, using AArch64 state, MSR or MRS access trapped to EL3.
 *     - MDCR_EL3.TDOSA, for accesses to powerdown debug registers, using AArch64 state, MSR or MRS
 *       access trapped to EL3.
 *     - MDCR_EL3.TPM, for accesses to Performance Monitor registers, using AArch64 state, MSR or MRS
 *       access trapped to EL3.
 *     - CPTR_EL3.TAM, for accesses to Activity Monitors registers, using AArch64 state, MSR or MRS access,
 *       trapped to EL3.
 *     - If FEAT_EVT is implemented, the following registers control traps for EL1 and EL0 Cache controls that use
 *       this EC value:
 *       - HCR_EL2.{TTLBOS, TTLBIS, TICAB, TOCU, TID4}.
 *       - HCR2.{TTLBIS, TICAB, TOCU, TID4}.
 *     - If FEAT_FGT is implemented:
 *       - SCR_EL3.FGTEn, for accesses to the fine-grained trap registers, MSR or MRS access at EL2 trapped to EL3.
 *       - HFGRTR_EL2 for reads and HFGWTR_EL2 for writes of registers, using AArch64 state, MSR or
 *         MRS access at EL0 and EL1 trapped to EL2.
 *       - HFGITR_EL2 for execution of system instructions, MSR or MRS access trapped to EL2
 *       - HDFGRTR_EL2 for reads and HDFGWTR_EL2 for writes of registers, using AArch64 state, MSR
 *         or MRS access at EL0 and EL1 state trapped to EL2.
 *       - HAFGRTR_EL2 for reads of Activity Monitor counters, using AArch64 state, MRS access at EL0 and
 *         EL1 trapped to EL2.
 *     - If FEAT_RNG_TRAP is implemented:
 *       - SCR_EL3.TRNDR for reads of RNDR and RNDRRS using AArch64 state, MRS access trapped to EL3.
 *     - If FEAT_SME is implemented:
 *       - CPTR_EL3.ESM, for MSR or MRS accesses to SMPRI_EL1 at EL1, EL2, and EL3, trapped to EL3.
 *       - CPTR_EL3.ESM, for MSR or MRS accesses to SMPRIMAP_EL2 at EL2 and EL3, trapped to EL3.
 *       - SCTLR_EL1.EnTP2, for MSR or MRS accesses to TPIDR2_EL0 at EL0, trapped to EL1 or EL2.
 *       - SCTLR_EL2.EnTP2, for MSR or MRS accesses to TPIDR2_EL0 at EL0, trapped to EL2.
 *       - SCR_EL3.EnTP2, for MSR or MRS accesses to TPIDR2_EL0 at EL0, EL1, and EL2, trapped to EL3.
 *     - If FEAT_NMI is implemented, HCRX_EL2.TALLINT, for MSR writes of ALLINT at EL1, trapped to EL2.
 */
union esr_iss_msr_mrs_data{
	struct{
		/*
		 * Direction, bit [0]
		 *     Indicates the direction of the trapped instruction.
		 *     0b0 Write access, including MSR instructions.
		 *     0b1 Read access, including MRS instructions.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		esr_iss_direction Direction:1;

		/*
		 * CRm, bits [4:1]
		 *     The CRm value from the issued instruction.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		uint16_t CRm:4;

		/*
		 * Rt, bits [9:5]
		 *     The Rt value from the issued instruction, the general-purpose register used for the transfer.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		uint16_t Rt:5;

		/*
		 * CRn, bits [13:10]
		 *     The CRn value from the issued instruction.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		uint16_t CRn:4;

		/*
		 * Op1, bits [16:14]
		 *     The Op1 value from the issued instruction.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		uint16_t Op1:3;

		/*
		 * Op2, bits [19:17]
		 *     The Op2 value from the issued instruction.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		uint16_t Op2:3;

		/*
		 * Op0, bits [21:20]
		 *     The Op0 value from the issued instruction.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		uint16_t Op0:2;

		/*
		 * Bits [24:22]
		 *     Reserved, RES0.
		 */
		uint16_t:3;
	}cdecl_attr_packed;
	uint32_t value:25;
}cdecl_attr_packed;
/*
 * ISS encoding for an exception from MSRR, MRRS, or 128-bit System instruction execution in AArch64 state
 */
union esr_iss_msrr_mrrs_data{
	struct{
		/*
		 * Direction, bit [0]
		 *     Indicates the direction of the trapped instruction.
		 *     0b0 Write access, including MSRR instructions.
		 *     0b1 Read access, including MRRS instructions.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		esr_iss_direction Direction:1;

		/*
		 * CRm, bits [4:1]
		 *     The CRm value from the issued instruction.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		uint16_t CRm:4;

		/*
		 * Bit [5]
		 *     Reserved, RES0.
		 */
		uint16_t:1;

		/*
		 * Rt, bits [9:6]
		 *     The Rt value from the issued instruction, the general-purpose register used for the transfer.
		 *     ----Note----
		 *     This value represents register pair of X[Rt:0], X[Rt:1].
		 *     ------------
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		uint16_t Rt:4;

		/*
		 * CRn, bits [13:10]
		 *     The CRn value from the issued instruction.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		uint16_t CRn:4;

		/*
		 * Op1, bits [16:14]
		 *     The Op1 value from the issued instruction.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		uint16_t Op1:3;

		/*
		 * Op2, bits [19:17]
		 *     The Op2 value from the issued instruction.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		uint16_t Op2:3;

		/*
		 * Op0, bits [21:20]
		 *     The Op0 value from the issued instruction.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		uint16_t Op0:2;

		/*
		 * Bits [24:22]
		 *     Reserved, RES0.
		 */
		uint16_t:3;
	}cdecl_attr_packed;
	uint32_t value:25;
}cdecl_attr_packed;
union esr_iss_tstart_data{
	struct{
		uint16_t:5;
		uint16_t Rd:5;
		uint16_t:14;
	}cdecl_attr_packed;
	uint32_t value:25;
}cdecl_attr_packed;
/*
 * ISS encoding for an exception due to SME functionality
 *   The accesses covered by this trap include:
 *   - Execution of SME instructions.
 *   - Execution of SVE and Advanced SIMD instructions, when the PE is in Streaming SVE mode.
 *   - Direct accesses of SVCR, SMCR_EL1, SMCR_EL2, SMCR_EL3.
 * The following fields describe the configuration settings for the traps that are reported using the EC value 0b011101:
 * - CPACR_EL1.SMEN, for execution of SME instructions, SVE instructions when the PE is in Streaming SVE
 *   mode, and instructions that directly access SVCR and SMCR_EL1 System registers at EL1 and EL0, trapped
 *   to EL1 or EL2.
 * - CPTR_EL2.SMEN and CPTR_EL2.TSM, for execution of SME instructions, SVE instructions when the PE
 *   is in Streaming SVE mode, and instructions that directly access SVCR, SMCR_EL1, SMCR_EL2 at EL2,
 *   EL1, or EL0, trapped to EL2.
 * - CPTR_EL3.ESM, for execution of SME instructions, SVE instructions when the PE is in Streaming SVE
 *   mode, and instructions that directly access SVCR, SMCR_EL1, SMCR_EL2, SMCR_EL3 from all
 *   Exception levels and any Security state, trapped to EL3.
 * - If FEAT_SME2 is implemented:
 *   - SMCR_EL1.EZT0, for accesses to ZT0 at EL1 and EL0, trapped to EL1 or EL2.
 *   - SMCR_EL2.EZT0, for accesses to ZT0 at EL2, EL1, and EL0, trapped to EL2.
 *   - SMCR_EL3.EZT0, for accesses to ZT0 at any Exception level, trapped to EL3.
 */
union esr_iss_sme_data{
	struct{
		/*
		 * SMTC, bits [2:0]
		 *     SME Trap Code. Identifies the reason for instruction trapping.
		 *     0b000 Access to SME functionality trapped as a result of CPACR_EL1.SMEN,
		 *           CPTR_EL2.SMEN, CPTR_EL2.TSM, or CPTR_EL3.ESM, that is not reported using
		 *           EC 0b000000.
		 *     0b001 Advanced SIMD, SVE, or SVE2 instruction trapped because PSTATE.SM is 1.
		 *     0b010 SME instruction trapped because PSTATE.SM is 0.
		 *     0b011 SME instruction trapped because PSTATE.ZA is 0.
		 *     0b100 When FEAT_SME2 is implemented:
		 *           Access to the SME2 ZT0 register trapped as a result of SMCR_EL1.EZT0,
		 *           SMCR_EL2.EZT0, or SMCR_EL3.EZT0.
		 *     All other values are reserved.
		 */
		esr_iss_sme_smtc SMTC:3;

		/*
		 * Bits [24:3]
		 *     Reserved, RES0
		 */
		uint32_t:22;
	}cdecl_attr_packed;
	uint32_t value:25;
}cdecl_attr_packed;
/*
 * ISS encoding for an exception from an Instruction Abort
 */
union esr_iss_ins_abrt_data{
	struct{
		/*
		 * IFSC, bits [5:0]
		 *     Instruction Fault Status Code.
		 *     For more information about the lookup level associated with a fault, see The lookup level associated
		 *     with MMU faults on page D8-5926.
		 *     If the S1PTW bit is set, then the level refers the level of the stage2 translation that is translating a
		 *     stage 1 translation walk.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		esr_iss_fsc IFSC:6;

		/*
		 * Bit [6]
		 *     Reserved, RES0.
		 */
		uint16_t:1;

		/*
		 * S1PTW, bit [7]
		 *     For a stage 2 fault, indicates whether the fault was a stage 2 fault on an access made for a
		 *     stage 1 translation table walk:
		 *     0b0 Fault not on a stage 2 translation for a stage 1 translation table walk.
		 *     0b1 Fault on the stage 2 translation of an access for a stage 1 translation table walk.
		 *     For any abort other than a stage 2 fault this bit is RES0.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		bool S1PTW:1;

		/*
		 * Bit [8]
		 *     Reserved, RES0.
		 */
		uint16_t:1;

		/*
		 * EA, bit [9]
		 *     External abort type. This bit can provide an IMPLEMENTATION DEFINED classification of
		 *     External aborts.
		 *     For any abort other than an External abort this bit returns a value of 0.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		bool EA:1;

		/*
		 * FnV, bit [10]
		 *     FAR not Valid, for a synchronous External abort other than a synchronous External abort on a
		 *     translation table walk.
		 *     0b0 FAR is valid.
		 *     0b1 FAR is not valid, and holds an UNKNOWN value.
		 *     This field is valid only if the IFSC code is 0b010000. It is RES0 for all other aborts.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		bool FnV:1;

		/*
		 * SET, bits [12:11]
		 *     When FEAT_RAS is implemented and (IFSC == 0b010000, or IFSC == 0b01001x or IFSC == 0b0101xx):
		 *     Synchronous Error Type. Describes the PE error state after taking the Instruction Abort exception.
		 *     0b00 Recoverable state (UER).
		 *     0b10 Uncontainable (UC).
		 *     0b11 Restartable state (UEO).
		 *     All other values are reserved.
		 *     ----Note----
		 *     Software can use this information to determine what recovery might be possible. Taking a
		 *     synchronous External Abort exception might result in a PE state that is not recoverable.
		 *     ------------
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 *     Otherwise:
		 *     Reserved, RES0.
		 */
		esr_iss_abrt_set SET:2;

		/*
		 * Bits [24:13]
		 *     Reserved, RES0.
		 */
		uint16_t:12;
	}cdecl_attr_packed;
	uint32_t value:25;
}cdecl_attr_packed;
/*
 * ISS encoding for an exception from a Data Abort
 *   When FEAT_LS64_V is implemented, if a memory access generated by an ST64BV instruction generates a Data
 *   Abort for a Translation fault, Access flag fault, or Permission fault, this ISS encoding includes ISS2, bits[36:32].
 *   When FEAT_LS64_ACCDATA is implemented, if a memory access generated by an ST64BV0 instruction
 *   generates a Data Abort for a Translation fault, Access flag fault, or Permission fault, this ISS encoding includes
 *   ISS2, bits[36:32].
 */
union esr_iss_data_abrt_data{
	struct{
		/*
		 * DFSC, bits [5:0]
		 *     Data Fault Status Code.
		 *     For more information about the lookup level associated with a fault, see The lookup level
		 *     associated with MMU faults on page D8-5926.
		 *     If the S1PTW bit is set, then the level refers the level of the stage2 translation that is
		 *     translating a stage 1 translation walk.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		esr_iss_fsc DFSC:6;

		/*
		 * WnR, bit [6]
		 *     Write not Read. Indicates whether a synchronous abort was caused by an instruction writing
		 *     to a memory location, or by an instruction reading from a memory location.
		 *     0b0 Abort caused by an instruction reading from a memory location.
		 *     0b1 Abort caused by an instruction writing to a memory location.
		 *     For faults on cache maintenance and address translation instructions, this bit always returns
		 *     a value of 1.
		 *     For faults from an atomic instruction that both reads and writes from a memory location, this
		 *     bit is set to 0 if a read of the address specified by the instruction would have generated the
		 *     fault which is being reported, otherwise it is set to 1. The architecture permits, but does not
		 *     require, a relaxation of this requirement such that for all stage 2 aborts on stage 1 translation
		 *     table walks for atomic instructions, the WnR bit is always 0.
		 *     This field is UNKNOWN for:
		 *     - An External abort on an Atomic access.
		 *     - A fault reported using a DFSC value of 0b110101 or 0b110001, indicating an unsupported
		 *       Exclusive or atomic access.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		bool WnR:1;

		/*
		 * S1PTW, bit [7]
		 *     For a stage 2 fault, indicates whether the fault was a stage 2 fault on an access made for a
		 *     stage 1 translation table walk:
		 *     0b0 Fault not on a stage 2 translation for a stage 1 translation table walk.
		 *     0b1 Fault on the stage 2 translation of an access for a stage 1 translation table walk.
		 *     For any abort other than a stage 2 fault this bit is RES0.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		bool S1PTW:1;

		/*
		 * CM, bit [8]
		 *     Cache maintenance. Indicates whether the Data Abort came from a cache maintenance or
		 *     address translation instruction:
		 *     0b0 The Data Abort was not generated by the execution of one of the System instructions
		 *         identified in the description of value 1.
		 *     0b1 The Data Abort was generated by either the execution of a cache maintenance
		 *         instruction or by a synchronous fault on the execution of an address translation
		 *         instruction. The DC ZVA, DC GVA, and DC GZVA instructions are not classified as
		 *         cache maintenance instructions, and therefore their execution cannot cause this
		 *         field to be set to 1.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		bool CM:1;

		/*
		 * EA, bit [9]
		 *     External abort type. This bit can provide an IMPLEMENTATION DEFINED classification of
		 *     External aborts.
		 *     For any abort other than an External abort this bit returns a value of 0.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		bool EA:1;

		/*
		 * FnV, bit [10]
		 *     FAR not Valid, for a synchronous External abort other than a synchronous External abort
		 *     on a translation table walk.
		 *     0b0 FAR is valid.
		 *     0b1 FAR is not valid, and holds an UNKNOWN value.
		 *     This field is valid only if the DFSC code is 0b010000. It is RES0 for all other aborts.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		bool FnV:1;

		/*
		 * LST, bits [12:11]
		 *     When (DFSC == 0b00xxxx || DFSC == 0b101011) && DFSC != 0b0000xx:
		 *         Load/Store Type. Used when a Translation fault, Access flag fault,
		 *         or Permission fault generates a Data Abort.
		 *         0b00 The instruction that generated the Data Abort is not specified.
		 *         0b01 When FEAT_LS64_V is implemented:
		 *              An ST64BV instruction generated the Data Abort.
		 *         0b10 When FEAT_LS64 is implemented:
		 *              An LD64B or ST64B instruction generated the Data Abort.
		 *         0b11 When FEAT_LS64_ACCDATA is implemented:
		 *              An ST64BV0 instruction generated the Data Abort.
		 *         The reset behavior of this field is:
		 *         - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		esr_iss_data_abrt_lst LST:2;

		/*
		 * VNCR, bit [13]
		 *     Indicates that the fault came from use of VNCR_EL2 register by EL1 code.
		 *     0b0 The watchpoint was not generated by the use of VNCR_EL2 by EL1 code.
		 *     0b1 When FEAT_NV2 is implemented:
		 *         The watchpoint was generated by the use of VNCR_EL2 by EL1 code.
		 *         This field is 0 in ESR_EL1.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		bool VNCR:1;

		/*
		 * AR, bit [14]
		 *     When ISV == 1:
		 *         Acquire/Release.
		 *         0b0 Instruction did not have acquire/release semantics.
		 *         0b1 Instruction did have acquire/release semantics.
		 *         When FEAT_LS64 is implemented, if a memory access generated by an LD64B or ST64B
		 *         instruction generates a Data Abort for a Translation fault, Access flag fault,
		 *         or Permission fault, then this field is 0.
		 *         When FEAT_LS64_V is implemented, if a memory access generated by an ST64BV instruction
		 *         generates a Data Abort for a Translation fault, Access flag fault, or Permission fault,
		 *         then this field is 0.
		 *         When FEAT_LS64_ACCDATA is implemented, if a memory access generated by an ST64BV0
		 *         instruction generates a Data Abort for a Translation fault, Access flag fault,
		 *         or Permission fault, then this field is 0.
		 *         This field is UNKNOWN when the value of ISV is UNKNOWN.
		 *         The reset behavior of this field is:
		 *         - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 *     Otherwise:
		 *         Reserved, RES0.
		 */
		bool AR:1;

		/*
		 * SF, bit [15]
		 *     When ISV == 1:
		 *         Sixty Four bit general-purpose register transfer. Width of the register
		 *         accessed by the instruction is 64-bit.
		 *         0b0 Instruction loads/stores a 32-bit general-purpose register.
		 *         0b1 Instruction loads/stores a 64-bit general-purpose register.
		 *         ----Note----
		 *         This field specifies the register width identified by the instruction,
		 *         not the Execution state.
		 *         ------------
		 *         When FEAT_LS64 is implemented, if a memory access generated by an LD64B or ST64B
		 *         instruction generates a Data Abort for a Translation fault, Access flag fault,
		 *         or Permission fault, then this field is 1.
		 *         When FEAT_LS64_V is implemented, if a memory access generated by an ST64BV instruction
		 *         generates a Data Abort for a Translation fault, Access flag fault, or Permission fault,
		 *         then this field is 1.
		 *         When FEAT_LS64_ACCDATA is implemented, if a memory access generated by an ST64BV0
		 *         instruction generates a Data Abort for a Translation fault, Access flag fault,
		 *         or Permission fault, then this field is 1.
		 *         This field is UNKNOWN when the value of ISV is UNKNOWN.
		 *         The reset behavior of this field is:
		 *         - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		esr_iss_data_abrt_sf SF:1;

		/*
		 * SRT, bits [20:16]
		 *     When ISV == 1:
		 *         Syndrome Register Transfer. The register number of the Wt/Xt/Rt operand of the
		 *         faulting instruction.
		 *         If the exception was taken from an Exception level that is using AArch32,
		 *         then this is the AArch64 view of the register. See Mapping of the general-purpose
		 *         registers between the Execution states on page D1-5403.
		 *         This field is UNKNOWN when the value of ISV is UNKNOWN.
		 *         The reset behavior of this field is:
		 *         - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 *     Otherwise:
		 *         Reserved, RES0.
		 */
		uint16_t SRT:5;

		/*
		 * SSE, bit [21]
		 *     When ISV == 1:
		 *         Syndrome Sign Extend. For a byte, halfword, or word load operation, indicates whether
		 *         the data item must be sign extended.
		 *         0b0 Sign-extension not required.
		 *         0b1 Data item must be sign-extended.
		 *         When FEAT_LS64 is implemented, if a memory access generated by an LD64B or ST64B
		 *         instruction generates a Data Abort for a Translation fault, Access flag fault,
		 *         or Permission fault, then this field is 0.
		 *         When FEAT_LS64_V is implemented, if a memory access generated by an ST64BV instruction
		 *         generates a Data Abort for a Translation fault, Access flag fault, or Permission fault,
		 *         then this field is 0.
		 *         When FEAT_LS64_ACCDATA is implemented, if a memory access generated by an ST64BV0
		 *         instruction generates a Data Abort for a Translation fault, Access flag fault,
		 *         or Permission fault, then this field is 0.
		 *         For all other operations, this field is 0.
		 *         This field is UNKNOWN when the value of ISV is UNKNOWN.
		 *         The reset behavior of this field is:
		 *         - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 *     Otherwise:
		 *         Reserved, RES0.
		 */
		bool SSE:1;

		/*
		 * SAS, bits [23:22]
		 *     When ISV == 1:
		 *         Syndrome Access Size. Indicates the size of the access attempted by the faulting operation.
		 *         0b00 Byte
		 *         0b01 Halfword
		 *         0b10 Word
		 *         0b11 Doubleword
		 *         When FEAT_LS64 is implemented, if a memory access generated by an LD64B or ST64B
		 *         instruction generates a Data Abort for a Translation fault, Access flag fault,
		 *         or Permission fault, then this field is 0b11.
		 *         When FEAT_LS64_V is implemented, if a memory access generated by an ST64BV instruction
		 *         generates a Data Abort for a Translation fault, Access flag fault, or Permission fault,
		 *         then this field is 0b11.
		 *         When FEAT_LS64_ACCDATA is implemented, if a memory access generated by an ST64BV0
		 *         instruction generates a Data Abort for a Translation fault, Access flag fault,
		 *         or Permission fault, then this field is 0b11.
		 *         This field is UNKNOWN when the value of ISV is UNKNOWN.
		 *         The reset behavior of this field is:
		 *         - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 *     Otherwise:
		 *         Reserved, RES0.
		 */
		esr_iss_data_abrt_sas SAS:2;

		/*
		 * ISV, bit [24]
		 *     Instruction Syndrome Valid. Indicates whether the syndrome information in ISS[23:14] is valid.
		 *     0b0 No valid instruction syndrome. ISS[23:14] are RES0.
		 *     0b1 ISS[23:14] hold a valid instruction syndrome.
		 *     In ESR_EL2, ISV is 1 when FEAT_LS64 is implemented and a memory access generated by an
		 *     LD64B or ST64B instruction generates a Data Abort for a Translation fault, Access flag fault,
		 *     or Permission fault.
		 *     In ESR_EL2, ISV is 1 when FEAT_LS64_V is implemented and a memory access generated by an
		 *     ST64BV instruction generates a Data Abort for a Translation fault, Access flag fault,
		 *     or Permission fault.
		 *     In ESR_EL2, ISV is 1 when FEAT_LS64_ACCDATA is implemented and a memory access
		 *     generated by an ST64BV0 instruction generates a Data Abort for a Translation fault,
		 *     Access flag fault, or Permission fault.
		 *     For other faults reported in ESR_EL2, ISV is 0 except for the following stage 2 aborts:
		 *     - AArch64 loads and stores of a single general-purpose register (including the register
		 *       specified with 0b11111, including those with Acquire/Release semantics, but excluding Load
		 *       Exclusive or Store Exclusive and excluding those with writeback).
		 *     - AArch32 instructions where the instruction:
		 *       - Is an LDR, LDA, LDRT, LDRSH, LDRSHT, LDRH, LDAH, LDRHT, LDRSB,
		 *         LDRSBT, LDRB, LDAB, LDRBT, STR, STL, STRT, STRH, STLH, STRHT, STRB,
		 *         STLB, or STRBT instruction.
		 *       - Is not performing register writeback.
		 *       - Is not using R15 as a source or destination register.
		 *     For these stage 2 aborts, ISV is UNKNOWN if the exception was generated in Debug state in memory
		 *     access mode, and otherwise indicates whether ISS[23:14] hold a valid syndrome.
		 *     For faults reported in ESR_EL1 or ESR_EL3, ISV is 1 when FEAT_LS64 is implemented and a
		 *     memory access generated by an LD64B or ST64B instruction generates a Data Abort for a
		 *     Translation fault, Access flag fault, or Permission fault.
		 *     For faults reported in ESR_EL1 or ESR_EL3, ISV is 1 when FEAT_LS64_V is implemented and a
		 *     memory access generated by an ST64BV instruction generates a Data Abort for a Translation fault,
		 *     Access flag fault, or Permission fault.
		 *     For faults reported in ESR_EL1 or ESR_EL3, ISV is 1 when FEAT_LS64_ACCDATA is
		 *     implemented and a memory access generated by an ST64BV0 instruction generates a Data Abort
		 *     for a Translation fault, Access flag fault, or Permission fault.
		 *     When FEAT_RAS is implemented, ISV is 0 for any synchronous External abort.
		 *     When FEAT_RAS is not implemented, it is IMPLEMENTATION DEFINED whether ISV is set to 1 or 0
		 *     on a synchronous External abort on a stage 2 translation table walk.
		 *     For ISS reporting, a stage 2 abort on a stage 1 translation table walk does not return a valid
		 *     instruction syndrome, and therefore ISV is 0 for these aborts.
		 *     When FEAT_MTE is implemented, for a synchronous Tag Check Fault abort taken to ELx,
		 *     ESR_ELx.FnV is 0 and FAR_ELx is valid.
		 *     When FEAT_MOPS is implemented, for a synchronous Data Abort on a Memory Copy and
		 *     Memory Set instruction, ISV is 0.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		bool ISV:1;
	}cdecl_attr_packed;
	struct{
		uint16_t:11;

		/*
		 * SET, bits [12:11]
		 *     When FEAT_RAS is implemented and (DFSC == 0b010000, or DFSC == 0b01001x or DFSC == 0b0101xx):
		 *         Synchronous Error Type. Used when a Syncronous External abort, not on a Translation
		 *         table walk or hardware update of the Translation table, generated the Data Abort.
		 *         Describes the PE error state after taking the Data Abort exception.
		 *         0b00 Recoverable state (UER).
		 *         0b10 Uncontainable (UC).
		 *         0b11 Restartable state (UEO).
		 *         ----Note----
		 *         Software can use this information to determine what recovery might be possible. Taking a
		 *         synchronous External Abort exception might result in a PE state that is not recoverable.
		 *         ------------
		 *         The reset behavior of this field is:
		 *         - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		esr_iss_abrt_set SET:2;

		uint16_t:2;

		/*
		 * FnP, bit [15]
		 *     When ISV == 0:
		 *         FAR not Precise.
		 *         0b0 The FAR holds the faulting virtual address that generated the Data Abort.
		 *         0b1 When FEAT_SME is implemented or FEAT_SVE is implemented:
		 *             The FAR holds any virtual address within the naturally-aligned granule that contains the
		 *             faulting virtual address that generated a Data Abort due to an SVE contiguous vector
		 *             load/store instruction, or an SME load/store instruction.
		 *             For more information about the naturally-aligned fault granule, see FAR_ELx (for
		 *             example, FAR_EL1).
		 *         The reset behavior of this field is:
		 *         - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		bool FnP:1;

		uint16_t:9;
	}cdecl_attr_packed;
	uint32_t value:25;
}cdecl_attr_packed;
/*
 * ISS encoding for an exception from the Memory Copy and Memory Set instructions
 */
union esr_iss_mem_ops_data{
	struct{
		/*
		 * sizereg, bits [4:0]
		 *     The size register value from the issued instruction, containing the number of bytes to be
		 *     transferred or set.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value
		 */
		uint16_t sizereg:5;

		/*
		 * srcreg, bits [9:5]
		 *     The source register value from the issued instruction, containing either the source address or
		 *     the source data.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		uint16_t srcreg:5;

		/*
		 * destreg, bits [14:10]
		 *     The destination register value from the issued instruction, containing the destination address.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		uint16_t destreg:5;

		/*
		 * Bit [15]
		 *     Reserved, RES0.
		 */
		uint16_t:1;

		/*
		 * OptionA, bit [16]
		 *     Algorithm type indicated by the PSTATE.C bit.
		 *     0b0 OptionB indicated by PSTATE.C is 0.
		 *     0b1 OptionA indicated by PSTATE.C is 1.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		bool OptionA:1;

		/*
		 * WrongOption, bit [17]
		 *     Algorithm option.
		 *     0b0 WrongOption is false.
		 *     0b1 WrongOption is true.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		bool WrongOption:1;

		/*
		 * FromEpilogue, bit [18]
		 *     Indicates whether the instruction belongs to the epilogue class of Memory Copy or Memory Set
		 *     instructions.
		 *     0b0 Not an epilogue instruction.
		 *     0b1 CPYE*, CPYFE*, SETE*, or SETGE* instruction.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		bool FromEpilogue:1;

		/*
		 * Options, bits [22:19]
		 *     Options : the Options field of the instruction.
		 *     For Memory Copy instructions, bits[22:19] forms the Options field, which holds the bits[15:12] of
		 *     the instruction.
		 *     For Memory Set instructions:
		 *     - Bits[22:21] are RES0.
		 *     - Bits[20:19] form the Options field, which holds the bits[13:12] of the instruction.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		uint16_t Options:4;

		/*
		 * isSETG, bit [23]
		 *     Indicates whether the instruction belongs to SETGM* or SETGE* class of instruction.
		 *     0b0 Not a SETGM* or SETGE* instruction.
		 *     0b1 SETGM* or SETGE* instruction.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		bool isSETG:1;

		/*
		 * MemInst, bit [24]
		 *     Indicates the memory instruction class causing the exception.
		 *     0b0 CPYFE*, CPYFM*, CPYE*, and CPYM* instructions.
		 *     0b1 SETE*, SETM*, SETGE*, and SETGM* instructions.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		bool MemInst:1;
	}cdecl_attr_packed;
	uint32_t value:25;
}cdecl_attr_packed;
/*
 * ISS encoding for an exception from a trapped floating-point exception
 *   In an implementation that supports the trapping of floating-point exceptions:
 *   - From an Exception level using AArch64, the FPCR.{IDE, IXE, UFE, OFE, DZE, IOE} bits enable each of
 *     the floating-point exception traps.
 *   - From an Exception level using AArch32, the FPSCR.{IDE, IXE, UFE, OFE, DZE, IOE} bits enable each of
 *     the floating-point exception traps.
 */
union esr_iss_trap_fpe_data{
	struct{
		/*
		 * IOF, bit [0]
		 *     Invalid Operation floating-point exception trapped bit.
		 *     If the TFV field is 0, this bit is UNKNOWN.
		 *     Otherwise, the possible values of this bit are:
		 *     0b0 Invalid Operation floating-point exception has not occurred.
		 *     0b1 Invalid Operation floating-point exception occurred during execution
		 *         of the reported instruction.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		bool IOF:1;

		/*
		 * DZF, bit [1]
		 *     Divide by Zero floating-point exception trapped bit.
		 *     If the TFV field is 0, this bit is UNKNOWN.
		 *     Otherwise, the possible values of this bit are:
		 *     0b0 Divide by Zero floating-point exception has not occurred.
		 *     0b1 Divide by Zero floating-point exception occurred during execution
		 *     of the reported instruction.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		bool DZF:1;

		/*
		 * OFF, bit [2]
		 *     Overflow floating-point exception trapped bit.
		 *     If the TFV field is 0, this bit is UNKNOWN.
		 *     Otherwise, the possible values of this bit are:
		 *     0b0 Overflow floating-point exception has not occurred.
		 *     0b1 Overflow floating-point exception occurred during execution of the reported instruction.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		bool OFF:1;

		/*
		 * UFF, bit [3]
		 *     Underflow floating-point exception trapped bit.
		 *     If the TFV field is 0, this bit is UNKNOWN.
		 *     Otherwise, the possible values of this bit are:
		 *     0b0 Underflow floating-point exception has not occurred.
		 *     0b1 Underflow floating-point exception occurred during execution of the reported instruction.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		bool UFF:1;

		/*
		 * IXF, bit [4]
		 *     Inexact floating-point exception trapped bit.
		 *     If the TFV field is 0, this bit is UNKNOWN.
		 *     Otherwise, the possible values of this bit are:
		 *     0b0 Inexact floating-point exception has not occurred.
		 *     0b1 Inexact floating-point exception occurred during execution of the reported instruction.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		bool TXF:1;

		/*
		 * Bits [6:5]
		 *     Reserved, RES0.
		 */
		uint16_t:2;

		/*
		 * IDF, bit [7]
		 *     Input Denormal floating-point exception trapped bit.
		 *     If the TFV field is 0, this bit is UNKNOWN.
		 *     Otherwise, the possible values of this bit are:
		 *     0b0 Input denormal floating-point exception has not occurred.
		 *     0b1 Input denormal floating-point exception occurred during execution of the reported instruction.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		bool IDF:1;

		/*
		 * VECITR, bits [10:8]
		 *     For a trapped floating-point exception from an instruction executed
		 *     in AArch32 state this field is RES1.
		 *     For a trapped floating-point exception from an instruction executed
		 *     in AArch64 state this field is UNKNOWN.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		uint16_t VECITR:3;

		/*
		 * Bits [22:11]
		 *     Reserved, RES0.
		 */
		uint16_t:12;

		/*
		 * TFV, bit [23]
		 *     Trapped Fault Valid bit. Indicates whether the IDF, IXF, UFF, OFF, DZF, and IOF bits hold valid
		 *     information about trapped floating-point exceptions.
		 *     0b0 The IDF, IXF, UFF, OFF, DZF, and IOF bits do not hold valid information about trapped
		 *         floating-point exceptions and are UNKNOWN.
		 *     0b1 One or more floating-point exceptions occurred during an operation performed while
		 *         executing the reported instruction. The IDF, IXF, UFF, OFF, DZF, and IOF bits indicate
		 *         trapped floating-point exceptions that occurred. For more information, see
		 *         Floating-point exceptions and exception traps on page A1-66.
		 *     It is IMPLEMENTATION DEFINED whether this field is set to 0 on an exception generated by a trapped
		 *     floating-point exception from an instruction that is performing floating-point operations on more
		 *     than one lane of a vector.
		 *     ----Note----
		 *     This is not a requirement. Implementations can set this field to 1 on a trapped floating-point
		 *     exception from an instruction and return valid information in the {IDF, IXF, UFF, OFF, DZF, IOF}
		 *     fields.
		 *     ------------
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		bool TFV:1;

		/*
		 * Bit [24]
		 *     Reserved, RES0.
		 */
		uint16_t:1;
	}cdecl_attr_packed;
	uint32_t value:25;
}cdecl_attr_packed;
/*
 * ISS encoding for an SError exception
 */
union esr_iss_serror_data{
	struct{
		/*
		 * DFSC, bits [5:0]
		 *     When FEAT_RAS is implemented:
		 *     Data Fault Status Code.
		 *     0b000000 Uncategorized error.
		 *     0b010001 Asynchronous SError interrupt.
		 *     All other values are reserved.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 *     Otherwise:
		 *     Reserved, RES0.
		 */
		esr_iss_fsc DFSC:6;

		/*
		 * Bits [8:6]
		 *     Reserved, RES0.
		 */
		uint16_t:3;

		/*
		 * EA, bit [9]
		 *     When FEAT_RAS is implemented and DFSC == 0b010001:
		 *         External abort type. Provides an IMPLEMENTATION DEFINED classification of External aborts.
		 *         The reset behavior of this field is:
		 *         - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 *     Otherwise:
		 *         Reserved, RES0.
		 */
		bool EA:1;

		/*
		 * AET, bits [12:10]
		 *     When FEAT_RAS is implemented and DFSC == 0b010001:
		 *         Asynchronous Error Type.
		 *         Describes the PE error state after taking the SError interrupt exception.
		 *         0b000 Uncontainable (UC).
		 *         0b001 Unrecoverable state (UEU).
		 *         0b010 Restartable state (UEO).
		 *         0b011 Recoverable state (UER).
		 *         0b110 Corrected (CE).
		 *         All other values are reserved.
		 *         If multiple errors are taken as a single SError interrupt exception,
		 *         the overall PE error state is reported.
		 *         ----Note----
		 *         Software can use this information to determine what recovery might be possible.
		 *         The recovery software must also examine any implemented fault records to determine
		 *         the location and extent of the error.
		 *         ------------
		 *         The reset behavior of this field is:
		 *         - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 *     Otherwise:
		 *         Reserved, RES0.
		 */
		esr_iss_serror_aet AET:3;

		/*
		 * IESB, bit [13]
		 *     When FEAT_IESB is implemented and DFSC == 0b010001:
		 *         Implicit error synchronization event.
		 *         0b0 The SError exception was either not synchronized by the implicit error synchronization
		 *             event or not taken immediately.
		 *         0b1 The SError exception was synchronized by the implicit error synchronization event and
		 *             taken immediately.
		 *         The reset behavior of this field is:
		 *         - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 *     Otherwise:
		 *         Reserved, RES0.
		 */
		bool IESB:1;

		/*
		 * Bits [23:14]
		 *     Reserved, RES0.
		 */
		uint16_t:10;

		/*
		 * IDS, bit [24]
		 *     IMPLEMENTATION DEFINED syndrome.
		 *     0b0 Bits [23:0] of the ISS field holds the fields described in this encoding.
		 *         ----Note----
		 *         If FEAT_RAS is not implemented, bits [23:0] of the ISS field are RES0.
		 *         ------------
		 *     0b1 Bits [23:0] of the ISS field holds IMPLEMENTATION DEFINED syndrome information that
		 *         can be used to provide additional information about the SError exception.
		 *     ----Note----
		 *     This field was previously called ISV.
		 *     ------------
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		bool IDS:1;
	}cdecl_attr_packed;
	uint32_t value:25;
}cdecl_attr_packed;
/*
 * ISS encoding for an exception from a Breakpoint or Vector Catch debug exception
 *   For more information about generating these exceptions:
 *   - For exceptions from AArch64, see Breakpoint exceptions on page D2-5427.
 *   - For exceptions from AArch32, see Breakpoint exceptions on page G2-9896
 *     and Vector Catch exceptions on page G2-9935.
 */
union esr_iss_break_dbg_data{
	struct{
		/*
		 * IFSC, bits [5:0]
		 *     Instruction Fault Status Code.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		esr_iss_fsc IFSC:6;

		/*
		 * Bits [24:6]
		 *     Reserved, RES0.
		 */
		uint32_t:19;
	}cdecl_attr_packed;
	uint32_t value:25;
}cdecl_attr_packed;
/*
 * ISS encoding for an exception from a Software Step exception
 *   For more information about generating these exceptions, see Software Step exceptions on page D2-5463.
 */
union esr_iss_soft_step_data{
	struct{
		/*
		 * IFSC, bits [5:0]
		 *     Instruction Fault Status Code.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		esr_iss_fsc IFSC:6;

		/*
		 * EX, bit [6]
		 *     Exclusive operation. If the ISV bit is set to 1, this bit indicates whether
		 *     a Load-Exclusive instruction was stepped.
		 *     0b0 An instruction other than a Load-Exclusive instruction was stepped.
		 *     0b1 A Load-Exclusive instruction was stepped.
		 *     If the ISV bit is set to 0, this bit is RES0, indicating no syndrome data is available.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		bool EX:1;

		/*
		 * Bits [23:7]
		 *     Reserved, RES0.
		 */
		uint32_t:17;

		/*
		 * ISV, bit [24]
		 *     Instruction syndrome valid. Indicates whether the EX bit, ISS[6], is valid, as follows:
		 *     0b0 EX bit is RES0.
		 *     0b1 EX bit is valid.
		 *     See the EX bit description for more information.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		bool ISV:1;
	}cdecl_attr_packed;
	uint32_t value:25;
}cdecl_attr_packed;
/*
 * ISS encoding for an exception from a Watchpoint exception
 *   For more information about generating these exceptions, see Watchpoint exceptions on page D2-5446.
 */
union esr_iss_watchpoint_data{
	struct{
		/*
		 * DFSC, bits [5:0]
		 *     Data Fault Status Code.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		esr_iss_fsc DFSC:6;

		/*
		 * WnR, bit [6]
		 *     Write not Read. Indicates whether the Watchpoint exception was caused by an instruction
		 *     writing to a memory location, or by an instruction reading from a memory location.
		 *     0b0 Watchpoint exception caused by an instruction reading from a memory location.
		 *     0b1 Watchpoint exception caused by an instruction writing to a memory location.
		 *     For Watchpoint exceptions on cache maintenance instructions, this bit always returns a value of 1.
		 *     For Watchpoint exceptions from an atomic instruction, this field is set to 0 if a
		 *     read of the location would have generated the Watchpoint exception, otherwise it is set to 1.
		 *     If multiple watchpoints match on the same access, it is UNPREDICTABLE which watchpoint generates
		 *     the Watchpoint exception.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		bool WnR:1;

		/*
		 * Bit [7]
		 *     Reserved, RES0.
		 */
		uint16_t:1;

		/*
		 * CM, bit [8]
		 *     Cache maintenance. Indicates whether the Watchpoint exception came from a
		 *     cache maintenance instruction:
		 *     0b0 The Watchpoint exception was not generated by the execution of one of the System
		 *         instructions identified in the description of value 1.
		 *     0b1 The Watchpoint exception was generated by the execution of a cache maintenance
		 *         instruction. The DC ZVA, DC GVA, and DC GZVA instructions are not classified as a
		 *         cache maintenance instructions, and therefore their execution does not cause this field
		 *         to be set to 1.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		bool CM:1;

		/*
		 * Bit [9]
		 *     Reserved, RES0.
		 */
		uint16_t:1;

		/*
		 * FnV, bit [10]
		 *     FAR not Valid.
		 *     0b0 The FAR is valid, and its value is as described by the FnP field.
		 *     0b1 When FEAT_SVE is implemented or FEAT_SME is implemented:
		 *     The FAR is invalid, and holds an UNKNOWN value.
		 */
		bool FnV:1;

		/*
		 * Bits [12:11]
		 *     Reserved, RES0.
		 */
		uint16_t:2;

		/*
		 * VNCR, bit [13]
		 *     Indicates that the watchpoint came from use of VNCR_EL2 register by EL1 code.
		 *     0b0 The watchpoint was not generated by the use of VNCR_EL2 by EL1 code.
		 *     0b1 When FEAT_NV2 is implemented:
		 *         The watchpoint was generated by the use of VNCR_EL2 by EL1 code.
		 *     This field is 0 in ESR_EL1.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		bool VNCR:1;

		/*
		 * Bit [14]
		 *     Reserved, RES0.
		 */
		uint16_t:1;

		/*
		 * FnP, bit [15]
		 *     FAR not Precise.
		 *     This field only has meaning if the FAR is valid; that is, when the FnV field is 0.
		 *     If the FnV field is 1, the FnP field is 0.
		 *     0b0 If the FnV field is 0, the FAR holds the virtual address of an access or set of contiguous
		 *         accesses that triggered a Watchpoint exception.
		 *     0b1 When FEAT_SVE is implemented or FEAT_SME is implemented:
		 *         The FAR holds any address within the smallest implemented translation granule that
		 *         contains the virtual address of an access or set of contiguous accesses that triggered a
		 *         Watchpoint exception.
		 */
		bool FnP:1;

		/*
		 * WPF, bit [16]
		 *     Watchpoint might be false-positive.
		 *     0b0 The watchpoint matched the original address of the access or set of contiguous accesses.
		 *     0b1 When FEAT_SVE is implemented or FEAT_SME is implemented:
		 *         The watchpoint matched an access or set of contiguous accesses where the lowest
		 *         accessed address was rounded down to the nearest multiple of 16 bytes and the highest
		 *         accessed address was rounded up to the nearest multiple of 16 bytes minus 1, but the
		 *         watchpoint might not have matched the original address of the access or set of
		 *         contiguous accesses.
		 */
		bool WPF:1;

		/*
		 * WPTV, bit [17]
		 *     When FEAT_SME is implemented or FEAT_Debugv8p2 is implemented:
		 *         Watchpoint number Valid.
		 *         0b0 The WPT field is invalid, and holds an UNKNOWN value.
		 *         0b1 The WPT field is valid, and holds the number of a watchpoint that triggered a
		 *             Watchpoint exception.
		 *         When a Watchpoint exception is triggered by a watchpoint match:
		 *         - If the PE sets any of FnV, FnP, or WPF to 1, then the PE sets WPTV to 1.
		 *         - If the PE sets all of FnV, FnP, and WPF to 0, then the PE sets WPTV to an IMPLEMENTATION
		 *         DEFINED value, 0 or 1.
		 *     Otherwise:
		 *         Reserved, RES0.
		 */
		bool WPTV:1;

		/*
		 * WPT, bits [23:18]
		 *     When FEAT_Debugv8p2 is implemented:
		 *         Watchpoint number.
		 *         All other values are reserved.
		 *     Otherwise:
		 *         Reserved, RES0.
		 */
		uint16_t WPT:6;

		/*
		 * Bit [24]
		 *     Reserved, RES0.
		 */
		uint16_t:1;
	}cdecl_attr_packed;
	uint32_t value:25;
}cdecl_attr_packed;
union esr_iss_breakpoint_data{
	struct{
		uint16_t Comment:16;
		uint32_t:9;
	}cdecl_attr_packed;
	uint32_t value:25;
}cdecl_attr_packed;
union esr_iss_eret_data{
	struct{
		bool ERETA:1;
		bool ERET:1;
		uint32_t:23;
	}cdecl_attr_packed;
	uint32_t value:25;
}cdecl_attr_packed;
union esr_iss_data{
	esr_iss_wfx_data wfx;
	esr_iss_mcr_mrc_data mcr_mrc;
	esr_iss_mcrr_mrrc_data mcrr_mrrc;
	esr_iss_ldc_stc_data ldc_stc;
	esr_iss_cpacr_data cpacr;
	esr_iss_ld64b_st64b_data ld64b_st64b;
	esr_iss_bti_data bti;
	esr_iss_fpac_data fpac;
	esr_iss_svc_data svc;
	esr_iss_msr_mrs_data msr_mrs;
	esr_iss_msrr_mrrs_data msrr_mrrs;
	esr_iss_tstart_data tstart;
	esr_iss_sme_data sme;
	esr_iss_ins_abrt_data ins_abrt;
	esr_iss_data_abrt_data data_abrt;
	esr_iss_mem_ops_data mem_ops;
	esr_iss_trap_fpe_data trap_fpe;
	esr_iss_serror_data serror;
	esr_iss_break_dbg_data break_dbg;
	esr_iss_soft_step_data soft_step;
	esr_iss_watchpoint_data watchpoint;
	esr_iss_breakpoint_data breakpoint;
	esr_iss_eret_data eret;
	uint32_t value:25;
};
union esr_data{
	struct{
		uint32_t:25;


		/*
		* IL, bit [25] 
		*     Instruction Length for synchronous exceptions. Possible values of this bit are:
		*     0b0 16-bit instruction trapped.
		*     0b1 32-bit instruction trapped. This value is also used when the exception is one of the 
		*         following:
		*         - An SError exception.
		*         - An Instruction Abort exception.
		*         - A PC alignment fault exception.
		*         - An SP alignment fault exception.
		*         - A Data Abort exception for which the value of the ISV bit is 0.
		*         - An Illegal Execution state exception.
		*         - Any debug exception except for Breakpoint instruction exceptions.
		*           For Breakpoint instruction exceptions, this bit has its standard meaning:
		*           - 0b0: 16-bit T32 BKPT instruction.
		*           - 0b1: 32-bit A32 BKPT instruction or A64 BRK instruction.
		*         - An exception reported using EC value 0b000000.
		*     The reset behavior of this field is:
		*     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		*/
		bool IL:1;

		/*
		 * EC, bits [31:26] 
		 *     Exception Class. Indicates the reason for the exception that this register holds information about.
		 *     For each EC value, the table references a subsection that gives information about:
		 *     - The cause of the exception, for example the configuration required to enable the trap.
		 *     - The encoding of the associated ISS.
		 *     All other EC values are reserved by Arm, and:
		 *     - Unused values in the range 0b000000 - 0b101100 (0x00 - 0x2C) are reserved for future use for 
		 *       synchronous exceptions.
		 *     - Unused values in the range 0b101101 - 0b111111 (0x2D - 0x3F) are reserved for future use, and 
		 *       might be used for synchronous or asynchronous exceptions.
		 *     The effect of programming this field to a reserved value is that behavior is CONSTRAINED UNPREDICTABLE.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		esr_ec EC:6;

		/*
		 * ISS2, bits [55:32] 
		 *     ISS2 encoding for an exception, the bit assignments are:
		 */
		uint32_t ISS2:24;

		/*
		 * Bits [63:56] 
		 *     Reserved, RES0
		 */
		uint16_t:8;
	}cdecl_attr_packed;
	struct{
		/*
		 * ISS, bits [24:0]
		 *     Instruction Specific Syndrome. Architecturally, this field can be defined independently for each
		 *     defined Exception class. However, in practice, some ISS encodings are used for more than one
		 *     Exception class.
		 *     Typically, an ISS encoding has a number of subfields. When an ISS subfield holds a register
		 *     number, the value returned in that field is the AArch64 view of the register number.
		 *     For an exception taken from AArch32 state, see Mapping of the general-purpose registers between
		 *     the Execution states on page D1-5403.
		 *     If the AArch32 register descriptor is 0b1111, then:
		 *     - If the instruction that generated the exception was not UNPREDICTABLE, the field takes the
		 *       value 0b11111.
		 *     - If the instruction that generated the exception was UNPREDICTABLE, the field takes an
		 *       UNKNOWN value that must be either:
		 *       - The AArch64 view of the register number of a register that might have been used at
		 *         the Exception level from which the exception was taken.
		 *       - The value 0b11111.
		 */
		esr_iss_data ISS;
	}cdecl_attr_packed;
	uint64_t value;
}cdecl_attr_packed;
#define HAVE_esr_data
#endif
#endif
#endif