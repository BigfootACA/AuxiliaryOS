/* SPDX-License-Identifier: GPL-2.0 */
#ifndef KERNEL_DRIVERS_STORAGE_SCSI_VIRTIO_SCSI_INTERNAL_H
#define KERNEL_DRIVERS_STORAGE_SCSI_VIRTIO_SCSI_INTERNAL_H

#include<stdint.h>
#include<stdbool.h>

static inline bool vscsi_request_expired(uint64_t start,uint64_t now,
	unsigned timeout_ms){
	return now-start>=timeout_ms;
}

#endif
