/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef KERNEL_DRIVERS_GPU_ADRENO_A6XX_H
#define KERNEL_DRIVERS_GPU_ADRENO_A6XX_H
#include"platform.h"

#define A6_CP_SQE_CNTL 0x808U
#define A6_RBBM_STATUS 0x210U
#define A6_RBBM_INT_MASK 0x38U
#define A6_GMU_POWER 0x1f8d0U
#define A6_GMU_SPTP 0x1a881U
#define A6_GMU_BOOT 0x1cbf8U
#define A6_GMU_GX_VOTE 0x1cbf9U
#define A6_GMU_MX_VOTE 0x1cbfaU

extern const adreno_backend adreno_gen6_backend;
extern const adreno_backend adreno_gen6_block_backend;
extern const adreno_platform_ops adreno_gen6_platform_ops;
extern int adreno_gen6_gmu_start(adreno_exec*exec);
extern int adreno_gen6_gmu_stop(adreno_exec*exec,bool force);
extern int adreno_gen6_block_gmu_start(adreno_exec*exec);
extern int adreno_gen6_block_gmu_stop(adreno_exec*exec,bool force);
extern int adreno_gen6_oob(adreno_exec*exec,bool on);
extern int adreno_gen6_active(adreno_exec*exec,bool active);
extern int adreno_gen6_hwcg_validate(const adreno_hwcg_data*data);
extern int adreno_gen6_hwcg(adreno_exec*exec,bool enable);
extern bool adreno_gen6_sqe_has_whereami(const void*data,size_t size);
extern bool adreno_gen6_gmu_irq(adreno_exec*exec,bool hfi);
extern void adreno_gen6_fault_state(adreno_exec*exec);
extern int adreno_gen6_snapshot(adreno_exec*exec,const uint32_t*regs,uint32_t*values,unsigned count);
extern int adreno_gen6_2d_emit(adreno_exec*exec,const adreno_2d_op*op,uint32_t*words,unsigned capacity,unsigned*count);
#endif
