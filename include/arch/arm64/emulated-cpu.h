/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef ARCH_ARM64_EMULATED_CPU_H
#define ARCH_ARM64_EMULATED_CPU_H

#include<defines.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<kernel/task/context.h>

typedef enum arm64_emulated_register{
	ARM64_EMULATED_VBAR,
	ARM64_EMULATED_TPIDR,
	ARM64_EMULATED_SPSR,
	ARM64_EMULATED_ELR,
	ARM64_EMULATED_ESR,
	ARM64_EMULATED_FAR,
	ARM64_EMULATED_DAIF,
	ARM64_EMULATED_SP_EL0,
	ARM64_EMULATED_SPSEL,
	ARM64_EMULATED_PAR,
	ARM64_EMULATED_CPACR,
	ARM64_EMULATED_REGISTER_COUNT,
}arm64_emulated_register;

typedef enum arm64_emulated_mode{
	ARM64_EMULATED_EL1T=4,
	ARM64_EMULATED_EL1H=5,
}arm64_emulated_mode;

#define ARM64_EMULATED_DAIF_MASK (UINT64_C(15)<<6)
#define ARM64_EMULATED_IRQ_MASK (UINT64_C(1)<<7)
#define ARM64_EMULATED_NZCV_MASK UINT64_C(0xf0000000)
#define ARM64_EMULATED_MODE_MASK UINT64_C(15)
#define ARM64_EMULATED_VECTOR_ALIGNMENT UINT64_C(2048)
#define ARM64_EMULATED_SPX_SYNC UINT64_C(0x200)
#define ARM64_EMULATED_EXCEPTION_LIMIT 8U
#define ARM64_EMULATED_REPEAT_LIMIT 8U
#define ARM64_EMULATED_CPACR_FP_ENABLE (UINT64_C(3)<<20)

typedef struct arm64_emulated_cpu{
	uint64_t registers[ARM64_EMULATED_REGISTER_COUNT];
	uint64_t sp_el1;
	uint64_t fault_pc;
	uint64_t fault_address;
	uint64_t fault_syndrome;
	unsigned exception_depth;
	unsigned repeated_faults;
}arm64_emulated_cpu;

extern void arm64_emulated_cpu_init(arm64_emulated_cpu*cpu);
#if defined(HAVE_cpu_context_aarch64)
/* The caller owns this thread state and validates any changed guest PC/SP or
 * vector against its execution domain before publishing the candidate state. */
extern int arm64_emulated_register_read(
	const arm64_emulated_cpu*cpu,const cpu_context_aarch64*frame,
	arm64_emulated_register reg,uint64_t*value
);
extern int arm64_emulated_register_write(
	arm64_emulated_cpu*cpu,cpu_context_aarch64*frame,
	arm64_emulated_register reg,uint64_t value
);
extern int arm64_emulated_exception_vector(const arm64_emulated_cpu*cpu,uint64_t*vector);
extern int arm64_emulated_exception_enter(arm64_emulated_cpu*cpu,cpu_context_aarch64*frame,uint64_t syndrome,uint64_t address);
extern int arm64_emulated_exception_return(arm64_emulated_cpu*cpu,cpu_context_aarch64*frame);
#endif

#endif
