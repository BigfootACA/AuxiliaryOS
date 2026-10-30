/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_CORE_DEVICE_SYNC_H
#define KERNEL_CORE_DEVICE_SYNC_H
#include<kernel/core/driver.h>

typedef struct device_sync_provider device_sync_provider;

/* Return the supplier's state index, or SIZE_MAX for an unrelated reference. */
typedef size_t(*device_sync_xlate)(const of_phandle_args*args,void*data);
typedef void(*device_sync_callback)(size_t index,void*data);

extern device_sync_provider*device_sync_register(device*dev,of_node*node,
	const char*property,size_t count,device_sync_xlate xlate,
	device_sync_callback sync,void*data);
/* Wait for callbacks before releasing the supplier or its firmware tree. */
extern void device_sync_unregister(device_sync_provider*provider);
extern void device_sync_enable(bool enabled);
extern void device_sync_flush(void);
#endif
