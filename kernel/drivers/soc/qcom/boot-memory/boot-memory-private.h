/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef QCOM_BOOT_MEMORY_PRIVATE_H
#define QCOM_BOOT_MEMORY_PRIVATE_H

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<string.h>

#define QCOM_BOOT_MAX_REGIONS 128U
/* EFI resource attributes: present, initialized and tested. */
#define QCOM_BOOT_READY_MEMORY 7U

typedef struct qcom_boot_region{
	char name[32];
	uint8_t base[8];
	uint8_t size[8];
	uint8_t hob[4];
	uint8_t resource[4];
	uint8_t attributes[4];
	uint8_t type[4];
	uint8_t cache[4];
	uint8_t partition[4];
}qcom_boot_region;

static_assert(sizeof(qcom_boot_region)==72,"Qualcomm firmware memory region ABI");

static inline uint32_t qcom_boot_le32(const void*pointer){
	const uint8_t*p=pointer;
	return (uint32_t)p[0]|((uint32_t)p[1]<<8)|((uint32_t)p[2]<<16)|((uint32_t)p[3]<<24);
}

static inline uint64_t qcom_boot_le64(const void*pointer){
	const uint8_t*p=pointer;
	return qcom_boot_le32(p)|((uint64_t)qcom_boot_le32(p+4)<<32);
}

extern bool qcom_boot_region_ram(const qcom_boot_region*region);
extern bool qcom_boot_native_handoff(const void*tree);
extern int qcom_boot_regions_validate(const qcom_boot_region*regions,size_t size,size_t count);
extern bool qcom_boot_loader_range(const qcom_boot_region*regions,size_t count,uint64_t base,uint64_t size);
extern int qcom_boot_image_validate(const qcom_boot_region*regions,size_t count,uint64_t base,uint64_t size);
extern int qcom_boot_config_info(const void*payload,size_t size,uint64_t*base,uint64_t*length);

#endif
