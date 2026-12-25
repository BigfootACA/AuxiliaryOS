/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef KERNEL_DRIVERS_GPU_ADRENO_BACKEND_H
#define KERNEL_DRIVERS_GPU_ADRENO_BACKEND_H

#include<defines.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>

typedef struct adreno_exec adreno_exec;
typedef struct adreno_exec_config adreno_exec_config;
typedef struct adreno_platform adreno_platform;
typedef struct adreno_mem adreno_mem;
typedef struct adreno_2d_op adreno_2d_op;
typedef struct device device;
typedef struct gfx2d_op gfx2d_op;
typedef struct adreno_reg{uint32_t reg,value;}adreno_reg;
typedef struct adreno_hwcg_data{const uint8_t*start,*end;}adreno_hwcg_data;
extern const adreno_hwcg_data adreno_a630_hwcg_data;
typedef struct adreno_gfx2d_ops{
	int(*prepare_engine)(adreno_exec*exec,device*dev);
	int(*test_batch)(adreno_exec*exec,const gfx2d_op*ops,size_t count);
	int(*register_engine)(adreno_exec*exec,device*dev);
	int(*unregister_engine)(adreno_exec*exec);
	bool(*registered)(adreno_exec*exec);
	int(*test_aperture)(adreno_exec*exec,uint64_t*iova,size_t*size);
}adreno_gfx2d_ops;
typedef struct adreno_platform_ops{
	int(*resources)(adreno_platform*gpu);
	int(*power)(void*context,bool on);
	int(*secure_init)(void*context);
	int(*zap)(void*context,bool on);
	int(*reset)(void*context);
}adreno_platform_ops;
typedef struct adreno_binding_info{
	const char*gmu,*downstream_gmu,*downstream_gpu,*legacy_gmu;
	uint32_t gpu_size,gmu_size,rscc_offset,rscc_size;
	uint32_t legacy_pdc_offset,legacy_pdc_seq_offset;
	bool downstream_rscc,separate_rscc,pdc,pdc_in_aop;
}adreno_binding_info;
typedef struct adreno_freq_level{uint32_t khz,level;}adreno_freq_level;
typedef struct adreno_block_layout{
	uint32_t retention,chipid,log,fence,sequence,hidden;
	unsigned tcs_offset,tcs_count;
}adreno_block_layout;
typedef struct adreno_legacy_opp{
	const char*compatible,*property;
	const adreno_freq_level*levels;
	unsigned count;
}adreno_legacy_opp;

enum adreno_family{
	ADRENO_3XX,ADRENO_5XX,
	ADRENO_6XX_GEN1,ADRENO_6XX_GEN2,ADRENO_6XX_GEN3,ADRENO_6XX_GEN4,
	ADRENO_7XX_GEN1,ADRENO_7XX_GEN2,ADRENO_7XX_GEN3,
	ADRENO_8XX_GEN1,ADRENO_8XX_GEN2,
};
enum adreno_gmu_mode{ADRENO_GMU_NONE,ADRENO_GMU_LEGACY,ADRENO_GMU_BLOCK};
enum adreno_fw_type{ADRENO_FW_GMU,ADRENO_FW_SQE,ADRENO_FW_AQE,ADRENO_FW_ZAP,
	ADRENO_FW_PM4,ADRENO_FW_PFP,ADRENO_FW_COUNT};

typedef struct adreno_backend{
	const adreno_platform_ops*platform;
	const adreno_gfx2d_ops*gfx2d;
	int(*emit_2d)(adreno_exec*exec,const adreno_2d_op*op,uint32_t*words,unsigned capacity,unsigned*count);
	bool paint,profile,secure_after_oob;
	unsigned paint_isa;
	const uint32_t*required;
	unsigned required_count;
	uint32_t rptr,wptr,int_status,int_clear,int_mask;
	uint32_t irq_fence,irq_fault;
	/* The GPU's line falls again within microseconds, handled or not: as a level it is missed. */
	bool irq_pulse;
	/* Not 0 after a fault of the CP; asked when the interrupt status is empty. 0: there is none. */
	uint32_t fault_record;
	void(*capture_fault)(adreno_exec*exec,uint32_t status);
	uint32_t(*packet)(unsigned opcode,unsigned words);
	int(*validate)(const adreno_exec_config*cfg);
	int(*cp_start)(adreno_exec*exec);
	int(*idle)(adreno_exec*exec);
	int(*get_rptr)(adreno_exec*exec,uint32_t*rptr);
	int(*write_wptr)(adreno_exec*exec,uint32_t wptr);
	unsigned(*flush)(adreno_exec*exec,uint32_t*words);
	int(*hwcg)(adreno_exec*exec);
	unsigned(*begin)(adreno_exec*exec,uint32_t*words);
	unsigned(*fence)(adreno_exec*exec,uint32_t*words,uint32_t sequence);
	int(*gmu_start)(adreno_exec*exec);
	int(*gmu_stop)(adreno_exec*exec,bool force);
	int(*oob)(adreno_exec*exec,bool on);
	int(*active)(adreno_exec*exec,bool active);
	bool(*gmu_irq)(adreno_exec*exec,bool hfi);
	void(*fault_state)(adreno_exec*exec);
}adreno_backend;

typedef struct adreno_info{
	const char*compatible;
	uint32_t chipid,gmu_chipid;
	enum adreno_family family;
	enum adreno_gmu_mode gmu;
	unsigned hfi_version;
	bool zap_resume,apriv,has_lpac;
	uint32_t gmem,gmem_base,highest_bank_bit,ubwc_version,iova_reserved_low;
	const adreno_reg*init;
	unsigned init_count;
	const uint32_t*protect;
	unsigned protect_count;
	unsigned protect_slots;
	const adreno_reg*hwcg,*gbif;
	const adreno_hwcg_data*hwcg_data;
	unsigned hwcg_count,gbif_count;
	uint32_t gmu_cgc;
	const uint32_t*bw_table;
	uint32_t ccu_cntl,blit_eco;
	uint64_t iova_min,iova_max;
	const adreno_legacy_opp*legacy_gx,*legacy_cx;
	const char*firmware[ADRENO_FW_COUNT];
	const adreno_backend*backend;
	const adreno_binding_info*binding;
	const adreno_block_layout*block;
	const void*registers;
	uint32_t rscc_sleep;
}adreno_info;

extern const adreno_info*adreno_info_lookup(uint32_t chipid);
extern const adreno_info*adreno_info_match(const char*compatible);
extern const adreno_backend adreno_gen8_backend;
extern const adreno_backend adreno_gen7_backend;
extern int adreno_block_gmu_start(adreno_exec*exec);
extern int adreno_block_gmu_stop(adreno_exec*exec,bool force);
extern const adreno_platform_ops adreno_gen8_platform_ops;
extern const adreno_gfx2d_ops adreno_shared_gfx2d_ops;
extern bool adreno_memory_valid(const adreno_mem*mem,size_t minimum,unsigned alignment,bool address32);
extern int adreno_ring_idle(adreno_exec*exec);
extern int adreno_ring_publish(adreno_exec*exec,const uint32_t*words,unsigned count);
extern int adreno_gen8_gmu_start(adreno_exec*exec);
extern int adreno_gen8_gmu_stop(adreno_exec*exec,bool force);
extern int adreno_gen8_oob(adreno_exec*exec,bool on);
extern int adreno_gen8_active(adreno_exec*exec,bool active);

#endif
