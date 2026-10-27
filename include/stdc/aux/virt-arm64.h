/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef AUX_VIRT_ARM64_H
#define AUX_VIRT_ARM64_H
#include<stdint.h>

typedef enum arm64_native_sysreg{
	NATIVE_ACTLR,
	NATIVE_CPACR,
	NATIVE_CONTEXTIDR,
	NATIVE_CSSELR,
	NATIVE_MAIR,
	NATIVE_AMAIR,
	NATIVE_VBAR,
	NATIVE_ELR,
	NATIVE_SPSR,
	NATIVE_ESR,
	NATIVE_FAR,
	NATIVE_PAR,
	NATIVE_AFSR0,
	NATIVE_AFSR1,
	NATIVE_TPIDR0,
	NATIVE_TPIDRRO,
	NATIVE_TPIDR1,
	NATIVE_CNTKCTL,
	NATIVE_CNTP_CTL,
	NATIVE_CNTP_CVAL,
	NATIVE_CNTV_CTL,
	NATIVE_CNTV_CVAL,
	NATIVE_TTBR0,
	NATIVE_TTBR1,
	NATIVE_TCR,
	NATIVE_SCTLR,
	NATIVE_ZCR,
	NATIVE_SMCR,
	NATIVE_TPIDR2,
	NATIVE_GCR,
	NATIVE_RGSR,
	NATIVE_TFSR,
	NATIVE_TFSRE0,
	NATIVE_SCXTNUM,
	NATIVE_MPIDR,
	NATIVE_SYSREG_COUNT,
}arm64_native_sysreg;

typedef struct arm64_native_state{
	uint64_t x[31];
	uint64_t sp_el0;
	uint64_t sp_el1;
	uint64_t pc;
	uint64_t pstate;
	uint64_t sys[NATIVE_SYSREG_COUNT];
	uint64_t cntvoff;
	union{
		uint64_t reserved_align;
		uint64_t tpidr_el2;
	};
	uint64_t q[32][2];
	uint32_t fpsr;
	uint32_t fpcr;
	uint64_t cntpoff;
}arm64_native_state;
#endif
