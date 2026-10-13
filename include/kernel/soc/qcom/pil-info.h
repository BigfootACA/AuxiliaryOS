/* SPDX-License-Identifier: GPL-2.0-only */
/* Qualcomm Peripheral Image Loader relocation information interface. */

#ifndef _INCLUDE_KERNEL_SOC_QCOM_PIL_INFO_H
#define _INCLUDE_KERNEL_SOC_QCOM_PIL_INFO_H

#include<stddef.h>
#include<stdint.h>

#ifdef __cplusplus
extern "C"{
#endif

extern int qcom_pil_info_store(const char*image,uint64_t base,size_t size);

#ifdef __cplusplus
}
#endif

#endif
