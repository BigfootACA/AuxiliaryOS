/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef ARCH_ARM64_NATIVE_LOWER_H
#define ARCH_ARM64_NATIVE_LOWER_H

#include<stdint.h>

/* Snapshot of shared, inactive logical EL1 controls while executing virtual
 * EL2. The caller leases this complete bank through run. Identical writes
 * additionally require prior notification and current TTBR authorization.
 * No physical active-bank register is changed by this assistance. Changed
 * writes, TLBI and all mode changes retain ordinary frontend handling. */
typedef struct arm64_native_nv_lower{
	uint64_t sctlr;
	uint64_t ttbr0;
	uint64_t ttbr1;
	uint64_t tcr;
	uint64_t mair;
}arm64_native_nv_lower;

#endif
