/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"description-private.h"
#include<kernel/core/device-snapshot.h>
#include<kernel/core/driver.h>

int acpi_description_collect_drivers(acpi_description_builder*builder){
	if(!builder)return EINVAL;
	mutex_lock_uninterruptible(&builder->lock);
	bool sealed=builder->sealed;
	mutex_unlock(&builder->lock);
	if(sealed)return EBUSY;
	const acpi_description_context*context=&builder->context;
	if(context->view==ACPI_RESOURCE_VIEW_GUEST&&!context->device_allowed)return EPERM;
	device_snapshot*snapshot=device_snapshot_take();
	if(!snapshot)return errno?:EBUSY;
	int error=0;
	for(size_t i=0;i<device_snapshot_count(snapshot);i++){
		device*dev=device_snapshot_at(snapshot,i);
		if(!dev||dev->status!=DEVICE_STARTED||!dev->driver||!dev->driver->acpi||!dev->driver->acpi->describe)continue;
		if(context->device_allowed&&!context->device_allowed(dev,context->policy))continue;
		error=dev->driver->acpi->describe(dev,context,builder);
		if(error)break;
	}
	device_snapshot_release(snapshot);
	return error;
}
