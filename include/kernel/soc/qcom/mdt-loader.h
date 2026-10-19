/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: GPL-2.0-only
 */

#ifndef _INCLUDE_KERNEL_SOC_QCOM_MDT_LOADER_H
#define _INCLUDE_KERNEL_SOC_QCOM_MDT_LOADER_H

#include<defines.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>

/*
 * Where Qualcomm boot firmware keeps the subsystem images: the image
 * directory of the FAT modem (NON-HLOS) partition. Without a slot suffix the
 * boot slot's copy is used, falling back to the other slot's.
 */
#define QCOM_FIRMWARE_PARTITION_DIR "vfat://[block:partlabel:modem]/image"

#define QCOM_MDT_TYPE_MASK   (7U<<24)
#define QCOM_MDT_TYPE_HASH   (2U<<24)
#define QCOM_MDT_RELOCATABLE BIT(27)

typedef struct device device;
typedef struct firmware firmware;
typedef struct qcom_scm_pas_context qcom_scm_pas_context;

typedef struct qcom_mdt_info{
	uint64_t minimum;
	uint64_t maximum;
	unsigned loadable_segments;
	bool relocatable;
}qcom_mdt_info;

typedef int(*qcom_mdt_segment_loaded)(void*context,unsigned index,uint64_t physical,size_t file_size,size_t memory_size);

extern int qcom_mdt_get_size(const firmware*fw,size_t*size);
extern int qcom_mdt_get_info(const firmware*fw,qcom_mdt_info*info);
extern int qcom_mdt_read_metadata(device*dev,const firmware*fw,const char*firmware_name,void**data,size_t*size);
extern int qcom_mdt_load_no_init(
	device*dev,const firmware*fw,const char*firmware_name,void*memory,uint64_t physical,size_t memory_size,uint64_t*relocation_base
);
extern int qcom_mdt_load_no_init_cb(
	device*dev,const firmware*fw,const char*firmware_name,void*memory,uint64_t physical,size_t memory_size,
	uint64_t*relocation_base,qcom_mdt_segment_loaded callback,void*context
);
extern int qcom_mdt_load(
	device*dev,const firmware*fw,const char*firmware_name,uint32_t pas_id,void*memory,uint64_t physical,size_t memory_size,
	uint64_t*relocation_base
);
extern int qcom_mdt_pas_load(
	qcom_scm_pas_context*context,const firmware*fw,const char*firmware_name,void*memory,uint64_t*relocation_base
);

#endif
