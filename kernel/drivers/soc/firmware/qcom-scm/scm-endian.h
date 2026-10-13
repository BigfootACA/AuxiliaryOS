/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef _KERNEL_DRIVERS_SOC_FIRMWARE_QCOM_SCM_ENDIAN_H
#define _KERNEL_DRIVERS_SOC_FIRMWARE_QCOM_SCM_ENDIAN_H

#include<defines.h>
#include<stddef.h>
#include<stdint.h>

static inline uint32_t qcom_scm_cpu_to_le32(uint32_t value){
#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
	return value;
#else
	return __builtin_bswap32(value);
#endif
}

static inline uint64_t qcom_scm_cpu_to_le64(uint64_t value){
#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
	return value;
#else
	return __builtin_bswap64(value);
#endif
}

#endif
