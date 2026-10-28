// SPDX-License-Identifier: GPL-2.0-only
#define TAG "qcom-iommu-fault"
#include<defines.h>
#include<errno.h>
#include"qcom-iommu.h"
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<platform.h>

int qcom_iommu_complete_fault(qcom_iommu_ctx*ctx,uint32_t status,int result){
	if(!ctx||!ctx->base||!(status&QCOM_IOMMU_FSR_FAULT))return EINVAL;
	mmio_write32(ctx->base+QCOM_IOMMU_CTX_FSR,status&QCOM_IOMMU_FSR_FAULT);
	mem_barrier();
	if(status&QCOM_IOMMU_FSR_SS)
		mmio_write32(ctx->base+QCOM_IOMMU_CTX_RESUME,
			result==EAGAIN?0U:QCOM_IOMMU_RESUME_TERMINATE);
	mem_barrier();
	return result;
}

bool qcom_iommu_fault_irq(unsigned irq,void*arg){
	qcom_iommu_ctx*ctx=arg;
	uint32_t status,syndrome;
	uint64_t address;
	(void)irq;
	if(!ctx||!ctx->base||ctx->secured_context)return false;
	status=mmio_read32(ctx->base+QCOM_IOMMU_CTX_FSR)&QCOM_IOMMU_FSR_FAULT;
	if(!status)return false;
	address=mmio_read64(ctx->base+QCOM_IOMMU_CTX_FAR);
	syndrome=mmio_read32(ctx->base+QCOM_IOMMU_CTX_FSYNR0);
	if(ctx->hw&&ctx->hw->dev)
		dev_err(ctx->hw->dev,
			"context %u fault status %#x address %#llx syndrome %#x",
			ctx->asid,status,(unsigned long long)address,syndrome);
	(void)qcom_iommu_complete_fault(ctx,status,EIO);
	return true;
}
