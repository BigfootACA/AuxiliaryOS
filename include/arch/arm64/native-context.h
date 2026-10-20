/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef ARCH_ARM64_NATIVE_CONTEXT_H
#define ARCH_ARM64_NATIVE_CONTEXT_H

#include<stdint.h>

#define ARM64_NV_CONTEXT_HCR_RW (UINT64_C(1)<<31)
#define ARM64_NV_CONTEXT_HCR_TGE (UINT64_C(1)<<27)

/* Optional private virtual EL2 state. sp_el1 is the inactive logical lower
 * stack, never the physical EL1 stack in the base effective register bank.
 * The frontend imports this group before routing exceptions/ERET/HVC.
 * Pending hardware exception state must be adopted before shadow accesses.
 * Shared translation controls and vector authorization are not in this group. */
typedef struct arm64_native_nv_context{
	uint64_t hcr;
	uint64_t sp_el1;
	uint64_t elr;
	uint64_t spsr;
	uint64_t esr;
	uint64_t far;
}arm64_native_nv_context;

#endif
