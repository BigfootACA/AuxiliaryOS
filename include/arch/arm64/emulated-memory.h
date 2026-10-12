/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef ARCH_ARM64_EMULATED_MEMORY_H
#define ARCH_ARM64_EMULATED_MEMORY_H

#include<kernel/task/context.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>

typedef enum arm64_emulated_memory_order{
	ARM64_MEMORY_RELAXED,
	ARM64_MEMORY_ACQUIRE,
	ARM64_MEMORY_RELEASE,
}arm64_emulated_memory_order;

typedef struct arm64_emulated_memory_access{
	uint64_t address;
	void*data;
	size_t size;
	unsigned element_size;
	arm64_emulated_memory_order order;
	bool write;
	bool unprivileged;
	bool sp_base;
}arm64_emulated_memory_access;

/* The callback validates the complete access and uses real authorized backing.
 * An aligned scalar element retains its architectural atomicity. The executor
 * provides ordering fences and publishes register/writeback/PC changes only
 * after a successful transfer. ENOSYS identifies unsupported/reserved encodings;
 * no exclusive monitor or single-thread atomic assumptions are introduced. */
typedef int(*arm64_emulated_memory_transfer)(void*context,const arm64_emulated_memory_access*access);

#if defined(HAVE_cpu_context_aarch64)
extern int arm64_emulate_load_store(
	cpu_context_aarch64*frame,uint32_t instruction,
	arm64_emulated_memory_transfer transfer,void*context
);
#endif

#endif
