/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _KERNEL_DRIVERS_SOC_FIRMWARE_QCOM_SCM_CALL_H
#define _KERNEL_DRIVERS_SOC_FIRMWARE_QCOM_SCM_CALL_H

#include<kernel/soc/qcom/scm.h>
#include<kernel/soc/dma.h>

extern int qcom_scm_smc_call(device*dev,const qcom_scm_desc*desc,qcom_scm_convention convention,qcom_scm_res*res,bool atomic);
extern int qcom_scm_legacy_call(device*dev,const qcom_scm_desc*desc,qcom_scm_res*res,bool atomic);
extern int qcom_scm_smc_get_waitq(uint32_t*wq_ctx,uint32_t*flags,uint32_t*more_pending);
extern int qcom_scm_wait_for_wq_completion(uint32_t wq_ctx);
extern int qcom_scm_remap_error(int64_t error);
extern int qcom_scm_ext_args_acquire(device*dev,void**cpu,dma_addr_t*dma);
extern void qcom_scm_ext_args_release(device*dev,void*cpu,dma_addr_t dma);

#endif
