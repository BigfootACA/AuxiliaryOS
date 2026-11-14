/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"description-private.h"
#include<kernel/core/device-snapshot.h>
#include<kernel/core/driver.h>
#include<kernel/core/initdata.h>
#include<kernel/core/log.h>

static int compare_providers(const acpi_driver_description*left,const acpi_driver_description*right){
	if(left->order!=right->order)return left->order<right->order?-1:1;
	const char*first=left->driver_id?left->driver_id:"";
	const char*second=right->driver_id?right->driver_id:"";
	return strcmp(first,second);
}

void acpi_description_sort_providers(acpi_driver_description*providers,size_t count){
	/* An insertion sort keeps the providers with the same order and driver id in place. */
	for(size_t i=1;i<count;i++){
		acpi_driver_description entry=providers[i];
		size_t j=i;
		while(j&&compare_providers(&providers[j-1],&entry)>0){
			providers[j]=providers[j-1];
			j--;
		}
		providers[j]=entry;
	}
}

static const driver_acpi_ops*description_ops(const driver*driver){
	if(driver->acpi&&driver->acpi->describe)return driver->acpi;
	FOREACH_INITDATA(INITDATA_ACPI_DESCRIPTION,item){
		const acpi_driver_description*description=item.data->value;
		if(
			description&&description->source==ACPI_DESCRIPTION_DRIVER&&description->driver_id&&
			!strcmp(description->driver_id,driver->id)
		)return description->ops;
	}
	return NULL;
}

int acpi_description_collect_platform(acpi_description_builder*builder){
	if(!builder)return EINVAL;
	int unusable=acpi_description_check_usable(builder);
	if(unusable)return unusable;
	size_t count=0;
	FOREACH_INITDATA(INITDATA_ACPI_DESCRIPTION,item){
		const acpi_driver_description*description=item.data->value;
		if(description&&description->source==ACPI_DESCRIPTION_PLATFORM&&description->collect)count++;
	}
	if(!count)return 0;
	acpi_driver_description*providers=calloc(count,sizeof(*providers));
	if(!providers)return ENOMEM;
	size_t index=0;
	FOREACH_INITDATA(INITDATA_ACPI_DESCRIPTION,item){
		const acpi_driver_description*description=item.data->value;
		if(!description||description->source!=ACPI_DESCRIPTION_PLATFORM||!description->collect)continue;
		providers[index++]=*description;
	}
	acpi_description_sort_providers(providers,index);
	int error=0;
	for(size_t i=0;i<index&&!error;i++)error=providers[i].collect(&builder->context,builder);
	free(providers);
	return error;
}

int acpi_description_collect_drivers(acpi_description_builder*builder){
	if(!builder)return EINVAL;
	int unusable=acpi_description_check_usable(builder);
	if(unusable)return unusable;
	const acpi_description_context*context=&builder->context;
	if(context->view==ACPI_RESOURCE_VIEW_GUEST&&!context->device_allowed)return EPERM;
	device_snapshot*snapshot=device_snapshot_take();
	if(!snapshot)return errno?:EBUSY;
	int error=0;
	for(size_t i=0;i<device_snapshot_count(snapshot);i++){
		device*dev=device_snapshot_at(snapshot,i);
		if(!dev||dev->status!=DEVICE_STARTED||!dev->driver)continue;
		const driver_acpi_ops*ops=description_ops(dev->driver);
		if(!ops||!ops->describe)continue;
		if(context->device_allowed&&!context->device_allowed(dev,context->policy))continue;
		/* Every device is described in a transaction, so a failure leaves
		 * no object of that device in the table set. */
		int begun=acpi_description_transaction_begin(builder);
		if(begun){
			log_warn("acpi: the description of %s cannot start: %d",dev->driver->id,begun);
			error=begun;
			break;
		}
		error=ops->describe(dev,context,builder);
		if(error){
			int undone=acpi_description_transaction_rollback(builder);
			if(undone){
				/* The builder cannot be undone, so the caller has to know
				 * that the table set is not usable any more. */
				log_warn("acpi: the description of %s cannot be undone: %d",dev->driver->id,undone);
				error=undone;
				break;
			}
			/* A device that cannot be described is left out of the table
			 * set of the platform; every other failure aborts the
			 * collection. */
			if(context->view==ACPI_RESOURCE_VIEW_PHYSICAL&&(error==ENOTSUP||error==ENODEV)){
				log_warn("acpi: %s does not describe its device: %d",dev->driver->id,error);
				error=0;
				continue;
			}
			log_warn("acpi: the description of %s failed: %d",dev->driver->id,error);
			break;
		}
		int done=acpi_description_transaction_commit(builder);
		if(done){
			log_warn("acpi: the description of %s cannot be committed: %d",dev->driver->id,done);
			error=done;
			break;
		}
	}
	device_snapshot_release(snapshot);
	return error;
}
