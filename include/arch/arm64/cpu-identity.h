/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef ARCH_ARM64_CPU_IDENTITY_H
#define ARCH_ARM64_CPU_IDENTITY_H

#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>

#define ARM_CPU_IDENTITY_CACHES 14U
#define ARM_CPU_IDENTITY_MAX 64U

typedef enum arm_cpu_cache_kind{
	ARM_CPU_CACHE_INSTRUCTION=1,
	ARM_CPU_CACHE_DATA=2,
	ARM_CPU_CACHE_UNIFIED=3,
}arm_cpu_cache_kind;

typedef struct arm_cpu_cache{
	uint8_t level;
	uint8_t kind;
	uint32_t ways;
	uint32_t sets;
	uint32_t line;
}arm_cpu_cache;

typedef struct arm_cpu_identity{
	uint64_t midr;
	uint64_t mpidr;
	unsigned cache_count;
	arm_cpu_cache caches[ARM_CPU_IDENTITY_CACHES];
}arm_cpu_identity;

extern void arm_cpu_identity_note(void);
extern bool arm_cpu_identity_get(size_t index,arm_cpu_identity*identity);

#endif
