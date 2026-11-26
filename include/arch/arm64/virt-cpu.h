/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef ARCH_ARM64_VIRT_CPU_H
#define ARCH_ARM64_VIRT_CPU_H

#include<stdint.h>
#include<stdbool.h>
#include<arch/arm64/native-virt.h>

#define ARM64_CPU_SYSREG(_op0,_op1,_crn,_crm,_op2) \
	(((_op0)<<14)|((_op1)<<11)|((_crn)<<7)|((_crm)<<3)|(_op2))

typedef struct arm64_guest_cpu arm64_guest_cpu;

typedef enum arm64_guest_id_register{
	GUEST_MIDR=ARM64_CPU_SYSREG(3,0,0,0,0),
	GUEST_REVIDR=ARM64_CPU_SYSREG(3,0,0,0,6),
	GUEST_PFR0=ARM64_CPU_SYSREG(3,0,0,4,0),
	GUEST_PFR1=ARM64_CPU_SYSREG(3,0,0,4,1),
	GUEST_PFR2=ARM64_CPU_SYSREG(3,0,0,4,2),
	GUEST_ZFR0=ARM64_CPU_SYSREG(3,0,0,4,4),
	GUEST_SMFR0=ARM64_CPU_SYSREG(3,0,0,4,5),
	GUEST_DFR0=ARM64_CPU_SYSREG(3,0,0,5,0),
	GUEST_DFR1=ARM64_CPU_SYSREG(3,0,0,5,1),
	GUEST_DFR2=ARM64_CPU_SYSREG(3,0,0,5,2),
	GUEST_AFR0=ARM64_CPU_SYSREG(3,0,0,5,4),
	GUEST_AFR1=ARM64_CPU_SYSREG(3,0,0,5,5),
	GUEST_ISAR0=ARM64_CPU_SYSREG(3,0,0,6,0),
	GUEST_ISAR1=ARM64_CPU_SYSREG(3,0,0,6,1),
	GUEST_ISAR2=ARM64_CPU_SYSREG(3,0,0,6,2),
	GUEST_ISAR3=ARM64_CPU_SYSREG(3,0,0,6,3),
	GUEST_MMFR0=ARM64_CPU_SYSREG(3,0,0,7,0),
	GUEST_MMFR1=ARM64_CPU_SYSREG(3,0,0,7,1),
	GUEST_MMFR2=ARM64_CPU_SYSREG(3,0,0,7,2),
	GUEST_MMFR3=ARM64_CPU_SYSREG(3,0,0,7,3),
	GUEST_MMFR4=ARM64_CPU_SYSREG(3,0,0,7,4),
	GUEST_AIDR=ARM64_CPU_SYSREG(3,1,0,0,7),
	GUEST_CTR=ARM64_CPU_SYSREG(3,3,0,0,1),
	GUEST_DCZID=ARM64_CPU_SYSREG(3,3,0,0,7),
	GUEST_CLIDR=ARM64_CPU_SYSREG(3,1,0,0,1),
	GUEST_CCSIDR=ARM64_CPU_SYSREG(3,1,0,0,0),
}arm64_guest_id_register;

typedef enum arm64_guest_debug_register{
	GUEST_MDSCR=ARM64_CPU_SYSREG(2,0,0,2,2),
	GUEST_MDCCINT=ARM64_CPU_SYSREG(2,0,0,2,0),
	GUEST_OSLAR=ARM64_CPU_SYSREG(2,0,1,0,4),
	GUEST_OSLSR=ARM64_CPU_SYSREG(2,0,1,1,4),
	GUEST_OSDLR=ARM64_CPU_SYSREG(2,0,1,3,4),
}arm64_guest_debug_register;

typedef enum arm64_guest_cache_kind{
	GUEST_CACHE_NONE,
	GUEST_CACHE_DATA_VA,
	GUEST_CACHE_INSTRUCTION_VA,
	GUEST_CACHE_DATA_ALL,
	GUEST_CACHE_INSTRUCTION_ALL,
}arm64_guest_cache_kind;

/* Control state is per vCPU. No physical debug comparator is exposed. */
typedef struct arm64_guest_debug{
	uint64_t mdscr;
	uint64_t mdccint;
	bool os_lock;
}arm64_guest_debug;

extern arm64_guest_cpu*arm64_guest_cpu_create(unsigned ipa_bits,bool gic_sysregs);
extern void arm64_guest_cpu_set_debug_id(arm64_guest_cpu*model,uint64_t id);
extern void arm64_guest_cpu_set_pmu_id(arm64_guest_cpu*model,bool available);
extern void arm64_guest_cpu_destroy(arm64_guest_cpu*model);
extern unsigned arm64_guest_cpu_reg_count(void);
extern uint16_t arm64_guest_cpu_reg_id(unsigned index);
extern int arm64_guest_cpu_read(arm64_guest_cpu*model,uint16_t reg,uint64_t*value);
extern int arm64_guest_cpu_write(arm64_guest_cpu*model,uint16_t reg,uint64_t value);
extern unsigned arm64_guest_cpu_cache_count(arm64_guest_cpu*model);
extern int arm64_guest_cpu_cache_selector(arm64_guest_cpu*model,unsigned index,unsigned*selector);
extern int arm64_guest_cpu_cache(arm64_guest_cpu*model,unsigned selector,uint32_t*value,bool write);
extern int arm64_guest_cpu_access(arm64_guest_cpu*model,arm64_native_state*state,uint16_t reg,uint64_t*value,bool write);
extern int arm64_guest_debug_access(arm64_guest_debug*state,uint16_t reg,uint64_t*value,bool write,bool migration);
extern arm64_guest_cache_kind arm64_guest_cache_classify(uint16_t reg);
/* Decode only actual trapped cache writes. Address translation, register
 * reads and stale syndromes on non-system exits have no cache effect. */
extern arm64_guest_cache_kind arm64_guest_exit_cache_kind(arm64_native_exit_reason reason,uint64_t esr);

#endif
