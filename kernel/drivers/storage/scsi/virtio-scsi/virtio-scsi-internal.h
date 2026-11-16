/* SPDX-License-Identifier: GPL-2.0 */
#ifndef KERNEL_DRIVERS_STORAGE_SCSI_VIRTIO_SCSI_INTERNAL_H
#define KERNEL_DRIVERS_STORAGE_SCSI_VIRTIO_SCSI_INTERNAL_H

#include<errno.h>
#include<stdint.h>
#include<stdbool.h>

static inline bool vscsi_request_expired(uint64_t start,uint64_t now,
	unsigned timeout_ms){
	return now-start>=timeout_ms;
}

static inline int vscsi_timeout_recover(
	void*context,int(*abort_task)(void*),bool(*drain)(void*),
	int(*reset_lun)(void*)
){
	if(!context||!abort_task||!drain||!reset_lun)return EINVAL;
	if(!abort_task(context)&&drain(context))return 0;
	if(!reset_lun(context)&&drain(context))return 0;
	return EIO;
}

#endif
