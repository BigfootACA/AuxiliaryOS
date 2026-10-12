/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_MM_ARM64_STAGE1_PRIVATE_H
#define KERNEL_MM_ARM64_STAGE1_PRIVATE_H

#include<kernel/mm/arm64-stage1.h>
#include<errno.h>
#include<string.h>

#define STAGE1_DESC_VALID UINT64_C(1)
#define STAGE1_DESC_TABLE UINT64_C(2)
#define STAGE1_DESC_AF (UINT64_C(1)<<10)
#define STAGE1_DESC_PXN (UINT64_C(1)<<53)
#define STAGE1_DESC_UXN (UINT64_C(1)<<54)
#define STAGE1_TABLE_PXN (UINT64_C(1)<<59)
#define STAGE1_TABLE_UXN (UINT64_C(1)<<60)
#define STAGE1_TABLE_NO_EL0 (UINT64_C(1)<<61)
#define STAGE1_TABLE_RO (UINT64_C(1)<<62)
#define STAGE1_TABLE_NS (UINT64_C(1)<<63)
#define STAGE1_DESC_PA_MASK UINT64_C(0x0000fffffffff000)
#define STAGE1_PAR_RES1 (UINT64_C(1)<<11)

typedef struct stage1_geometry{
	uint64_t address;
	uint64_t table;
	uint64_t pa_mask;
	unsigned page_shift;
	unsigned index_bits;
	unsigned root_bits;
	unsigned first_level;
	bool upper;
	bool hierarchical_disabled;
}stage1_geometry;

extern int stage1_geometry_prepare(
	const arm64_stage1_state*state,uint64_t address,arm64_stage1_access access,
	stage1_geometry*geometry,arm64_stage1_translation*translation
);
extern int stage1_fault(
	arm64_stage1_translation*translation,arm64_stage1_fault_class fault,
	unsigned level,bool walk
);

#endif
