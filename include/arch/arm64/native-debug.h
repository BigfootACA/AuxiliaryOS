/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef ARCH_ARM64_NATIVE_DEBUG_H
#define ARCH_ARM64_NATIVE_DEBUG_H

#define ARM64_DEBUG_VERSION 6
#define ARM64_DEBUG_MAX_LEGACY_VERSION 10
#define ARM64_DEBUG_BRP_SHIFT 12
#define ARM64_DEBUG_WRP_SHIFT 20
#define ARM64_DEBUG_COUNT_MASK 0xf0f0f000
#define ARM64_DEBUG_MDSCR_MASK 0xa001
#define ARM64_DEBUG_BCR_MASK 0x00ff01e7
#define ARM64_DEBUG_WCR_MASK 0x1f1f1fff
#define ARM64_DEBUG_COMPARATORS 16

#ifndef _ASM_FILE
#include<stdint.h>

typedef struct arm64_debug_comparator{
	uint64_t address;
	uint64_t control;
}arm64_debug_comparator;

/* Optional physical backing for the frontend's trapped debug registers.
 * Only the guest's values are exposed through the engine state group. */
typedef struct arm64_native_debug{
	uint64_t id;
	uint64_t mdscr;
	arm64_debug_comparator breakpoints[ARM64_DEBUG_COMPARATORS];
	arm64_debug_comparator watchpoints[ARM64_DEBUG_COMPARATORS];
}arm64_native_debug;

extern uint64_t arm64_native_debug_id(void);
#endif
#endif
