/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef KERNEL_STORAGE_NVME_H
#define KERNEL_STORAGE_NVME_H

#include<kernel/storage/block.h>

#define NVME_ADMIN_IDENTIFY 0x06U
#define NVME_NVM_WRITE 0x01U
#define NVME_IDENTIFY_DATA_SIZE 4096U
#define NVME_TIMEOUT_MS 5000U
#define NVME_TIMEOUT_MAX_MS 30000U

#ifdef CONFIG_BLK_DEV_NVME
extern uint32_t nvme_disk_version(gendisk*disk);
extern int nvme_disk_passthru_identify(
	gendisk*disk,uint32_t namespace_id,uint8_t cns,void*buffer,size_t length,
	uint32_t completion[4],uint32_t*version,uint32_t timeout_ms
);
#else
header_func uint32_t nvme_disk_version(gendisk*disk){(void)disk;return 0;}
header_func int nvme_disk_passthru_identify(
	gendisk*disk,uint32_t namespace_id,uint8_t cns,void*buffer,size_t length,
	uint32_t completion[4],uint32_t*version,uint32_t timeout_ms
){
	(void)disk;(void)namespace_id;(void)cns;(void)buffer;(void)length;
	(void)completion;(void)version;(void)timeout_ms;
	return ENOTSUP;
}
#endif

#endif
