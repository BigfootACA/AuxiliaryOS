/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef INCLUDE_KERNEL_SOC_QCOM_SMEM_H
#define INCLUDE_KERNEL_SOC_QCOM_SMEM_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>

#define QCOM_SMEM_HOST_ANY ((unsigned)-1)

extern bool qcom_smem_is_available(void);
extern int qcom_smem_alloc(unsigned host,unsigned item,size_t size);
extern void*qcom_smem_get(unsigned host,unsigned item,size_t*size);
extern int qcom_smem_get_free_space(unsigned host);
extern uint64_t qcom_smem_virt_to_phys(const void*pointer);
extern int qcom_smem_bust_hwspin_lock_by_host(unsigned host);
extern int qcom_smem_get_soc_id(uint32_t*id);
extern int qcom_smem_get_feature_code(uint32_t*code);
extern int qcom_smem_get_soc_code(uint32_t*code);
extern int qcom_socinfo_parse_code(const void*info,size_t size,uint32_t*code);
extern const char*qcom_soc_id_name(uint32_t id);
extern const char*qcom_soc_product_name(const void*fdt,uint32_t id);

#endif
