/*
 *
 * Copyright (C) 2013-2023 Arm Limited or its affiliates. All rights reserved.
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * From Arm(C) Architecture Reference Manual for A-profile architecture
 * ARM DDI 0487J.a ID042523
 *
 */

#ifndef _ARM_REFERENCE_CPACR_H
#define _ARM_REFERENCE_CPACR_H
#ifndef _ASM_FILE
typedef union cpacr_data cpacr_data;
typedef enum cpacr_2bit cpacr_2bit;
typedef enum cpacr_1bit cpacr_1bit;

enum cpacr_2bit{
	CPACR_4BIT_ALL_TRAPPED  = 0,
	CPACR_4BIT_TRAP_EL0     = 1,
	CPACR_4BIT_ALL_TRAPPED2 = 2,
	CPACR_4BIT_NO_TRAPPED   = 3,
};

enum cpacr_1bit{
	CPACR_2BIT_NO_TRAPPED   = 0,
	CPACR_2BIT_ALL_TRAPPED  = 1,
};

#if \
	defined(HAVE_bool)&&\
	defined(HAVE_uint8_t)&&\
	defined(HAVE_uint16_t)&&\
	defined(HAVE_uint32_t)&&\
	defined(HAVE_uint64_t)&&\
	defined(cdecl_attr_packed)
union cpacr_data{
	struct{
		/*
		 * Bits [15:0]
		 *     Reserved, RES0.
		 */
		uint16_t RES0_1:16;

		/*
		 * ZEN, bits [17:16]
		 *     When FEAT_SVE is implemented:
		 *         Traps execution at EL1 and EL0 of SVE instructions when the PE is not in Streaming SVE mode,
		 *         and instructions that directly access the ZCR_EL1 System register to EL1, or to EL2 when EL2
		 *         is implemented and enabled in the current Security state and HCR_EL2.TGE is 1.
		 *         The exception is reported using ESR_ELx.EC value 0x19.
		 *         A trap taken as a result of CPACR_EL1.ZEN has precedence over a trap taken as a result of
		 *         CPACR_EL1.FPEN.
		 *         0b00    This control causes execution of these instructions at EL1 and EL0 to be trapped.
		 *         0b01    This control causes execution of these instructions at EL0 to be trapped, but does
		 *                 not cause execution of any instructions at EL1 to be trapped.
		 *         0b10    This control causes execution of these instructions at EL1 and EL0 to be trapped.
		 *         0b11    This control does not cause execution of any instructions to be trapped.
		 *         The reset behavior of this field is:
		 *         - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 *     Otherwise:
		 *         Reserved, RES0.
		 */
		cpacr_2bit ZEN:2;

		/*
		 * Bits [19:18]
		 *     Reserved, RES0.
		 */
		uint16_t RES0_2:2;

		/*
		 * FPEN, bits [21:20]
		 *     Traps execution at EL1 and EL0 of instructions that access the Advanced SIMD and floating-point
		 *     registers from both Execution states to EL1, reported using ESR_ELx.EC value 0x07, or to EL2
		 *     reported using ESR_ELx.EC value 0x00 when EL2 is implemented and enabled in the current Security
		 *     state and HCR_EL2.TGE is 1, as follows:
		 *     - In AArch64 state, accesses to FPCR, FPSR, any of the SIMD and floating-point registers
		 *       V0-V31, including their views as D0-D31 registers or S0-31 registers.
		 *     - In AArch32 state, FPSCR, and any of the SIMD and floating-point registers Q0-15, including
		 *       their views as D0-D31 registers or S0-31 registers.
		 *     Traps execution at EL1 and EL0 of SME and SVE instructions to EL1, or to EL2 when EL2 is
		 *     implemented and enabled for the current Security state and HCR_EL2.TGE is 1. The exception is
		 *     reported using ESR_ELx.EC value 0x07.
		 *     A trap taken as a result of CPACR_EL1.SMEN has precedence over a trap taken as a result of
		 *     CPACR_EL1.FPEN.
		 *     A trap taken as a result of CPACR_EL1.ZEN has precedence over a trap taken as a result of
		 *     CPACR_EL1.FPEN.
		 *     0b00    This control causes execution of these instructions at EL1 and EL0 to be trapped.
		 *     0b01    This control causes execution of these instructions at EL0 to be trapped, but does not
		 *             cause execution of any instructions at EL1 to be trapped.
		 *     0b10    This control causes execution of these instructions at EL1 and EL0 to be trapped.
		 *     0b11    This control does not cause execution of any instructions to be trapped.
		 *     Writes to MVFR0, MVFR1, and MVFR2 from EL1 or higher are CONSTRAINED UNPREDICTABLE
		 *     and whether these accesses can be trapped by this control depends on implemented CONSTRAINED
		 *     UNPREDICTABLE behavior.
		 *     ----Note----
		 *     - Attempts to write to the FPSID count as use of the registers for accesses from EL1 or higher.
		 *     - Accesses from EL0 to FPSID, MVFR0, MVFR1, MVFR2, and FPEXC are UNDEFINED, and any resulting
		 *       exception is higher priority than an exception that would be generated because the value of
		 *       CPACR_EL1.FPEN is not 0b11.
		 *     ------------
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		cpacr_2bit FPEN:2;

		/*
		 * Bits [23:22]
		 *     Reserved, RES0.
		 */
		uint16_t RES0_3:2;

		/*
		 * SMEN, bits [25:24]
		 *     When FEAT_SME is implemented:
		 *         Traps execution at EL1 and EL0 of SME instructions, SVE instructions when FEAT_SVE is not
		 *         implemented or the PE is in Streaming SVE mode, and instructions that directly access the
		 *         SVCR or SMCR_EL1 System registers to EL1, or to EL2 when EL2 is implemented and enabled in
		 *         the current Security state and HCR_EL2.TGE is 1.
		 *         When instructions that directly access the SVCR System register are trapped with reference
		 *         to this control, the MSR SVCRSM, MSR SVCRZA, and MSR SVCRSMZA instructions are also trapped.
		 *         The exception is reported using ESR_ELx.EC value of 0x1D, with an ISS code of 0x0000000.
		 *         This field does not affect whether Streaming SVE or SME register values are valid.
		 *         A trap taken as a result of CPACR_EL1.SMEN has precedence over a trap taken as a result of
		 *         CPACR_EL1.FPEN.
		 *         0b00    This control causes execution of these instructions at EL1 and EL0 to be trapped.
		 *         0b01    This control causes execution of these instructions at EL0 to be trapped, but does
		 *                 not cause execution of any instructions at EL1 to be trapped.
		 *         0b10    This control causes execution of these instructions at EL1 and EL0 to be trapped.
		 *         0b11    This control does not cause execution of any instructions to be trapped.
		 *         The reset behavior of this field is:
		 *         - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 *     Otherwise:
		 *         Reserved, RES0
		 */
		cpacr_2bit SMEN:2;

		/*
		 * Bits [27:26]
		 *     Reserved, RES0
		 */
		uint16_t RES0_4:2;

		/*
		 * TTA, bit [28]
		 *     Traps EL0 and EL1 System register accesses to all implemented trace registers from both Execution
		 *     states to EL1, or to EL2 when it is implemented and enabled in the current Security state and
		 *     HCR_EL2.TGE is 1, as follows:
		 *     - In AArch64 state, accesses to trace registers are trapped, reported using ESR_ELx.EC value 0x18.
		 *     - In AArch32 state, MRC and MCR accesses to trace registers are trapped, reported using
		 *       ESR_ELx.EC value 0x05.
		 *     - In AArch32 state, MRRC and MCRR accesses to trace registers are trapped, reported using
		 *       ESR_ELx.EC value 0x0C.
		 *     0b0 This control does not cause any instructions to be trapped.
		 *     0b1 This control causes EL0 and EL1 System register accesses to all implemented trace registers
		 *         to be trapped.
		 *     ----Note----
		 *     - The ETMv4 architecture and ETE do not permit EL0 to access the trace registers. If the trace
		 *       unit implements FEAT_ETMv4 or FEAT_ETE, EL0 accesses to the trace registers are UNDEFINED, and
		 *       any resulting exception is higher priority than an exception that would be generated because
		 *       the value of CPACR_EL1.TTA is 1.
		 *     - The Arm architecture does not provide traps on trace register accesses through the optional
		 *       memory-mapped interface.
		 *     ------------
		 *     System register accesses to the trace registers can have side-effects. When a System register
		 *     access is trapped, any side-effects that are normally associated with the access do not occur
		 *     before the exception is taken.
		 *     If System register access to the trace functionality is not implemented, this bit is RES0.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		cpacr_1bit TTA:1;

		/*
		 * Bit [29]
		 *     Reserved, RES0.
		 */
		uint16_t RES0_5:1;

		/*
		 * TAM, bit [30]
		 *     When FEAT_AMUv1 is implemented:
		 *         Trap Activity Monitor access. Traps EL1 and EL0 accesses to all Activity Monitor registers to
		 *         EL2, as follows:
		 *         - In AArch64 state, accesses to the following registers are trapped to EL2, reported using
		 *           ESR_ELx.EC value 0x18:
		 *           - AMUSERENR_EL0, AMCFGR_EL0, AMCGCR_EL0, AMCNTENCLR0_EL0, AMCNTENCLR1_EL0,
		 *             AMCNTENSET0_EL0, AMCNTENSET1_EL0, AMCR_EL0, AMEVCNTR0<n>_EL0, AMEVCNTR1<n>_EL0,
		 *             AMEVTYPER0<n>_EL0, and AMEVTYPER1<n>_EL0.
		 *         - In AArch32 state, MRC or MCR accesses to the following registers are trapped to EL2 and
		 *           reported using ESR_ELx.EC value 0x03:
		 *           - AMUSERENR, AMCFGR, AMCGCR, AMCNTENCLR0, AMCNTENCLR1, AMCNTENSET0, AMCNTENSET1, AMCR,
		 *           AMEVTYPER0<n>, and AMEVTYPER1<n>.
		 *         - In AArch32 state, MRRC or MCRR accesses to AMEVCNTR0<n> and AMEVCNTR1<n>, are trapped to
		 *              EL2, reported using ESR_ELx.EC value 0x04.
		 *         0b0 Accesses from EL1 and EL0 to Activity Monitor registers are not trapped.
		 *         0b1 Accesses from EL1 and EL0 to Activity Monitor registers are trapped to EL2, when EL2 is
		 *             enabled in the current Security state.
		 *         The reset behavior of this field is:
		 *         - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 *     Otherwise:
		 *         Reserved, RES0.
		 */
		cpacr_1bit TAM:1;

		/*
		 * TCPAC, bit [31]
		 *     In AArch64 state, traps accesses to CPACR_EL1 from EL1 to EL2, when EL2 is enabled in the current
		 *     Security state. The exception is reported using ESR_ELx.EC value 0x18.
		 *     In AArch32 state, traps accesses to CPACR from EL1 to EL2, when EL2 is enabled in the current
		 *     Security state. The exception is reported using ESR_ELx.EC value 0x03.
		 *     0b0 This control does not cause any instructions to be trapped.
		 *     0b1 EL1 accesses to CPACR_EL1 and CPACR are trapped to EL2, when EL2 is enabled in
		 *         the current Security state.
		 *     When HCR_EL2.TGE is 1, this control does not cause any instructions to be trapped.
		 *     ----Note----
		 *     CPACR_EL1 and CPACR are not accessible at EL0.
		 *     ------------
		 *     The reset behavior of this field is:
		 *     - On a Warm reset, this field resets to an architecturally UNKNOWN value.
		 */
		cpacr_1bit TCPAC:1;

		/*
		 * Bits [63:32]
		 *     Reserved, RES0.
		 */
		uint64_t RES0_6:32;
	}cdecl_attr_packed;
	uint64_t value;
}cdecl_attr_packed;
#define HAVE_cpacr_data
#endif
#if defined(header_func)&&defined(HAVE_uint8_t)
#if defined(HAVE_cpacr_data)
FUNC_RW_SYSREG(cpacr_el1,cpacr_data)
FUNC_RW_SYSREG(cptr_el2,cpacr_data)
FUNC_RW_SYSREG(cptr_el3,cpacr_data)
#endif
#endif
#endif
#define CPACR_ZEN_BIT_OFF   16
#define CPACR_ZEN_BIT_LEN   2
#define CPACR_FPEN_BIT_OFF  20
#define CPACR_FPEN_BIT_LEN  2
#define CPACR_SMEN_BIT_OFF  24
#define CPACR_SMEN_BIT_LEN  2
#define CPACR_TTA_BIT_OFF   28
#define CPACR_TTA_BIT_LEN   1
#define CPACR_TAM_BIT_OFF   30
#define CPACR_TAM_BIT_LEN   1
#define CPACR_TCPAC_BIT_OFF 30
#define CPACR_TCPAC_BIT_LEN 1

#endif
