/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _KERNEL_DRIVERS_SOC_FIRMWARE_QCOM_SCM_CALL_H
#define _KERNEL_DRIVERS_SOC_FIRMWARE_QCOM_SCM_CALL_H

#include<defines.h>
#include<kernel/soc/qcom/scm.h>
#include<kernel/soc/dma.h>

typedef struct qcom_scm_legacy_command{
	uint32_t length;
	uint32_t buffer_offset;
	uint32_t response_offset;
	uint32_t id;
	uint8_t buffer[];
}cdecl_attr_packed qcom_scm_legacy_command;

typedef struct qcom_scm_legacy_response{
	uint32_t length;
	uint32_t buffer_offset;
	uint32_t complete;
}cdecl_attr_packed qcom_scm_legacy_response;

extern int qcom_scm_smc_call(device*dev,const qcom_scm_desc*desc,qcom_scm_convention convention,qcom_scm_res*res,bool atomic);
extern int qcom_scm_legacy_call(device*dev,const qcom_scm_desc*desc,qcom_scm_res*res,bool atomic);
extern int qcom_scm_smc_get_waitq(uint32_t*wq_ctx,uint32_t*flags,uint32_t*more_pending);
extern int qcom_scm_wait_for_wq_completion(uint32_t wq_ctx);
extern int qcom_scm_remap_error(int64_t error);
extern int qcom_scm_ext_args_acquire(device*dev,void**cpu,dma_addr_t*dma);
extern void qcom_scm_ext_args_release(device*dev,void*cpu,dma_addr_t dma);

typedef struct qcom_scm_test_transport{
	void*context;
	void(*smc)(void*context,const uint64_t args[8],uint64_t result[4]);
	int(*wait)(void*context,uint32_t wq_ctx);
	void(*sleep)(void*context,unsigned milliseconds);
	int(*ext_acquire)(void*context,device*dev,void**cpu,dma_addr_t*dma);
	void(*ext_release)(void*context,device*dev,void*cpu,dma_addr_t dma);
	int(*dma_alloc)(void*context,device*dev,size_t size,void**cpu,dma_addr_t*dma);
	void(*dma_free)(void*context,device*dev,size_t size,void*cpu,dma_addr_t dma);
	void(*dma_sync)(void*context,device*dev,dma_addr_t dma,size_t size,
		dma_direction direction,bool for_cpu);
}qcom_scm_test_transport;

extern int qcom_scm_smc_call_with_transport(
	device*dev,const qcom_scm_desc*desc,qcom_scm_convention convention,
	qcom_scm_res*res,bool atomic,const qcom_scm_test_transport*transport
);
extern int qcom_scm_legacy_call_with_transport(
	device*dev,const qcom_scm_desc*desc,qcom_scm_res*res,bool atomic,
	const qcom_scm_test_transport*transport
);
extern int qcom_scm_smc_get_waitq_with_transport(
	uint32_t*wq_ctx,uint32_t*flags,uint32_t*more_pending,
	const qcom_scm_test_transport*transport
);

#endif
