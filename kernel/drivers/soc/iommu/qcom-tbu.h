/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_SOC_IOMMU_QCOM_TBU_H
#define KERNEL_DRIVERS_SOC_IOMMU_QCOM_TBU_H

#include<stdbool.h>
#include<stdint.h>

typedef struct arm_smmu_hw arm_smmu_hw;
typedef struct arm_smmu_domain arm_smmu_domain;
struct iommu_fwspec;

extern bool qcom_tbu_smmu_busy(arm_smmu_hw*hw);
extern int qcom_tbu_ready(arm_smmu_hw*hw,const struct iommu_fwspec*specs,unsigned count);
extern int qcom_tbu_iova_to_phys(arm_smmu_domain*domain,uint32_t sid,uint64_t iova,uint64_t*phys);

#endif
