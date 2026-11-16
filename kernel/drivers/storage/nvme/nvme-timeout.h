/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef KERNEL_DRIVERS_STORAGE_NVME_TIMEOUT_H
#define KERNEL_DRIVERS_STORAGE_NVME_TIMEOUT_H

#include<errno.h>
#include<stdbool.h>
#include<stdint.h>

typedef int(*nvme_timeout_abort_fn)(void*context,uint16_t queue_id,uint16_t command_id);
typedef int(*nvme_timeout_reset_fn)(void*context);

static inline int nvme_timeout_recover(
	bool*failed,bool*recovering,void*context,
	nvme_timeout_abort_fn abort_command,nvme_timeout_reset_fn reset_controller,
	uint16_t queue_id,uint16_t command_id
){
	int r;
	if(!failed||!recovering||!context||!abort_command||!reset_controller)return EINVAL;
	*failed=true;
	*recovering=true;
	r=abort_command(context,queue_id,command_id);
	if(r)r=reset_controller(context);
	*recovering=false;
	*failed=!!r;
	return r;
}

#endif
