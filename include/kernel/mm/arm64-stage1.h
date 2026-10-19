/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_MM_ARM64_STAGE1_H
#define KERNEL_MM_ARM64_STAGE1_H

#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>

typedef enum arm64_stage1_register{
	ARM64_STAGE1_SCTLR,
	ARM64_STAGE1_TTBR0,
	ARM64_STAGE1_TTBR1,
	ARM64_STAGE1_TCR,
	ARM64_STAGE1_MAIR,
	ARM64_STAGE1_PAR,
	ARM64_STAGE1_REGISTER_COUNT,
}arm64_stage1_register;

typedef enum arm64_stage1_access{
	ARM64_STAGE1_READ=1U<<0,
	ARM64_STAGE1_WRITE=1U<<1,
	ARM64_STAGE1_EXECUTE=1U<<2,
	ARM64_STAGE1_ACCESS_MASK=ARM64_STAGE1_READ|ARM64_STAGE1_WRITE|ARM64_STAGE1_EXECUTE,
}arm64_stage1_access;

typedef enum arm64_stage1_level{
	ARM64_STAGE1_EL0,
	ARM64_STAGE1_EL1,
	ARM64_STAGE1_EL2,
}arm64_stage1_level;

typedef enum arm64_stage1_regime{
	ARM64_STAGE1_REGIME_EL1_EL0,
	/* Ordinary EL2, HCR_EL2.E2H=0; VHE uses the EL1-style two-range format. */
	ARM64_STAGE1_REGIME_EL2,
}arm64_stage1_regime;

typedef enum arm64_stage1_fault_class{
	ARM64_STAGE1_ADDRESS_SIZE=0x00,
	ARM64_STAGE1_TRANSLATION=0x04,
	ARM64_STAGE1_ACCESS_FLAG=0x08,
	ARM64_STAGE1_PERMISSION=0x0c,
	ARM64_STAGE1_EXTERNAL_WALK=0x14,
}arm64_stage1_fault_class;

#define ARM64_STAGE1_SCTLR_M (UINT64_C(1)<<0)
#define ARM64_STAGE1_SCTLR_A (UINT64_C(1)<<1)
#define ARM64_STAGE1_SCTLR_C (UINT64_C(1)<<2)
#define ARM64_STAGE1_SCTLR_SA (UINT64_C(1)<<3)
#define ARM64_STAGE1_SCTLR_ITD (UINT64_C(1)<<7)
#define ARM64_STAGE1_SCTLR_SED (UINT64_C(1)<<8)
#define ARM64_STAGE1_SCTLR_I (UINT64_C(1)<<12)
#define ARM64_STAGE1_SCTLR_WXN (UINT64_C(1)<<19)
#define ARM64_STAGE1_SCTLR_RES1 UINT64_C(0x30d00800)
#define ARM64_STAGE1_SCTLR_EL2_RES1 UINT64_C(0x30c50830)
/* Arm ARM D24: ITD and SED are RES1 without FEAT_AA32EL0. */
#define ARM64_STAGE1_SCTLR_NO_AA32_EL0_RES1 (ARM64_STAGE1_SCTLR_ITD|ARM64_STAGE1_SCTLR_SED)
#define ARM64_STAGE1_TCR_EPD0 (UINT64_C(1)<<7)
#define ARM64_STAGE1_TCR_EPD1 (UINT64_C(1)<<23)
#define ARM64_STAGE1_TCR_TBI0 (UINT64_C(1)<<37)
#define ARM64_STAGE1_TCR_TBI1 (UINT64_C(1)<<38)
#define ARM64_STAGE1_TCR_HA (UINT64_C(1)<<39)
#define ARM64_STAGE1_TCR_HD (UINT64_C(1)<<40)
#define ARM64_STAGE1_TCR_HPD0 (UINT64_C(1)<<41)
#define ARM64_STAGE1_TCR_HPD1 (UINT64_C(1)<<42)
#define ARM64_STAGE1_TCR_TBID0 (UINT64_C(1)<<51)
#define ARM64_STAGE1_TCR_TBID1 (UINT64_C(1)<<52)
#define ARM64_STAGE1_TCR_DS (UINT64_C(1)<<59)
#define ARM64_STAGE1_TCR_EL2_RES1 ((UINT64_C(1)<<31)|(UINT64_C(1)<<23))
#define ARM64_STAGE1_TCR_EL2_PS_SHIFT 16U
#define ARM64_STAGE1_TCR_EL2_TBI (UINT64_C(1)<<20)
#define ARM64_STAGE1_TCR_EL2_HA (UINT64_C(1)<<21)
#define ARM64_STAGE1_TCR_EL2_HD (UINT64_C(1)<<22)
#define ARM64_STAGE1_TCR_EL2_HPD (UINT64_C(1)<<24)
#define ARM64_STAGE1_TCR_EL2_TBID (UINT64_C(1)<<29)
#define ARM64_STAGE1_TCR_EL2_DS (UINT64_C(1)<<32)
#define ARM64_STAGE1_PA_MASK UINT64_C(0x0000ffffffffffff)

typedef struct arm64_stage1_context{
	arm64_stage1_level level;
	bool unprivileged;
	bool pan;
	bool uao;
	bool address_translate;
}arm64_stage1_context;

typedef struct arm64_stage1_state{
	uint64_t registers[ARM64_STAGE1_REGISTER_COUNT];
	uint64_t generation;
	/* Select once after init, before writing this regime's register bank. */
	arm64_stage1_regime regime;
}arm64_stage1_state;

/* Effective physical EL1 controls for NV=1/NV1=1/NV2=0. These retain
 * ordinary EL2 descriptor permissions under hardware NV; they are not an
 * EL1 software-walker state and never replace the canonical virtual bank. */
typedef struct arm64_stage1_nv_registers{
	uint64_t sctlr,ttbr0,ttbr1,tcr,mair;
}arm64_stage1_nv_registers;

typedef struct arm64_stage1_physical_ops{
	int(*read)(void*context,uint64_t address,void*data,size_t size);
	/* Legacy table reads and all final translated accesses use this check.
	 * Guest-controlled descriptors cannot enlarge physical access rights. */
	int(*authorize)(void*context,uint64_t address,size_t size,arm64_stage1_access access);
	/* Optional fused table-read operation. It must authorize READ for the
	 * complete physical span and retain backing/protection validity through
	 * the copy. A failure is a table-walk fault. Final operand authorization
	 * always uses authorize, including when this callback is supplied. */
	int(*read_authorized)(void*context,uint64_t address,void*data,size_t size);
}arm64_stage1_physical_ops;

typedef struct arm64_stage1_translation{
	uint64_t physical;
	uint64_t page_size;
	uint64_t descriptor;
	uint64_t descriptor_address;
	size_t span;
	arm64_stage1_access permissions;
	uint8_t level;
	uint8_t mair;
	uint8_t shareability;
	bool non_secure;
	bool identity;
	uint8_t fault_status;
	bool table_walk_fault;
}arm64_stage1_translation;

/* The caller serializes register changes, translations and physical backing
 * lifetime. Callbacks may sleep; this core does not hold a spinlock. */
extern void arm64_stage1_init(arm64_stage1_state*state);
extern int arm64_stage1_register_read(const arm64_stage1_state*state,arm64_stage1_register reg,uint64_t*value);
extern int arm64_stage1_register_write(arm64_stage1_state*state,arm64_stage1_register reg,uint64_t value);
extern void arm64_stage1_invalidate(arm64_stage1_state*state);
/* Ordinary non-VHE EL2 only. Errors leave the destination unchanged. */
extern int arm64_stage1_export_nv(const arm64_stage1_state*state,arm64_stage1_nv_registers*registers);
extern int arm64_stage1_translate(
	const arm64_stage1_state*state,const arm64_stage1_physical_ops*ops,void*physical,
	uint64_t address,size_t size,arm64_stage1_access access,const arm64_stage1_context*context,
	arm64_stage1_translation*translation
);
extern int arm64_stage1_address_translate(
	arm64_stage1_state*state,const arm64_stage1_physical_ops*ops,void*physical,
	uint64_t address,arm64_stage1_access access,arm64_stage1_level level
);

#endif
