/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef INCLUDE_KERNEL_STORAGE_SCSI_READONLY_H
#define INCLUDE_KERNEL_STORAGE_SCSI_READONLY_H

#include<kernel/storage/scsi.h>

extern int scsi_readonly_validate(const uint8_t*cdb,size_t cdb_size,unsigned direction,
	size_t bytes,unsigned block_size,uint64_t*lba,uint32_t*blocks);
extern bool scsi_readonly_is_write_opcode(uint8_t opcode);

#endif
