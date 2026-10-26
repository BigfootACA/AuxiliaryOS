/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef KERNEL_DRIVERS_SOC_IOMMU_QCOM_QTB500_H
#define KERNEL_DRIVERS_SOC_IOMMU_QCOM_QTB500_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>

#define QTB500_FENCEREQ 0x410U
#define QTB500_FENCEACK 0x418U
#define QTB500_INFLD0 0x430U
#define QTB500_INFLD1 0x438U
#define QTB500_INFLD2 0x440U
#define QTB500_TRIGGER 0x448U
#define QTB500_STATUS 0x450U
#define QTB500_OUTFLD0 0x458U
#define QTB500_PORT_SNAPSHOT(n) (0xc10U+(size_t)(n)*16U)

extern size_t qcom_qtb500_register_size(unsigned ports);
extern void qcom_qtb500_halt(void*base,bool halt);
extern bool qcom_qtb500_halted(void*base);
extern int qcom_qtb500_translate(void*base,size_t size,uint32_t sid,uint64_t iova,uint64_t*phys);
extern void qcom_qtb500_outstanding(void*base,unsigned ports);

#endif
