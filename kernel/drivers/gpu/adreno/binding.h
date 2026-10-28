/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef KERNEL_DRIVERS_GPU_ADRENO_BINDING_H
#define KERNEL_DRIVERS_GPU_ADRENO_BINDING_H

#include<assert.h>
#include<kernel/core/driver.h>
struct adreno_info;
struct adreno_legacy_opp;

typedef struct adreno_dt_region{
	uint64_t address,size;
}adreno_dt_region;

typedef struct adreno_dt_binding{
	const struct adreno_info*info;
	of_node gmu;
	adreno_dt_region gpu_regs,gmu_regs,rscc,pdc,pdc_seq;
	bool downstream,legacy;
}adreno_dt_binding;

typedef struct adreno_dt_level{
	uint32_t khz,level,bandwidth;
}adreno_dt_level;

extern int adreno_dt_parse(of_node*node,adreno_dt_binding*out);
extern int adreno_dt_gmu_check(of_node*node);
extern int adreno_dt_iommu_sources(device*dev,of_node*nodes,unsigned capacity,unsigned*count);
extern int adreno_dt_gmu_iommu_sources(device*dev,of_node*nodes,unsigned capacity,unsigned*count);
extern int adreno_dt_legacy_bus(of_node*node,uint32_t*master,uint32_t*slave);
extern int adreno_dt_legacy_zap(of_node*node,of_node*out);
extern int adreno_dt_legacy_levels(of_node*node,bool gx,const struct adreno_legacy_opp*opp,
	adreno_dt_level*levels,unsigned capacity,unsigned*count);
extern int adreno_dt_levels(of_node*node,bool gx,uint32_t speed_bin,uint32_t soc_code,
	adreno_dt_level*levels,unsigned capacity,unsigned*count);
#endif
