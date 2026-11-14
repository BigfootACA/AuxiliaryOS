/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "acpi-tables"
#include"generate-private.h"
#include<kernel/core/log.h>

static acpi_description_builder*physical_builder(void){
	const acpi_description_context context={.view=ACPI_RESOURCE_VIEW_PHYSICAL,.generation=1,.major=6,.minor=6};
	return acpi_description_create(&context);
}

static int collect_physical(acpi_description_builder*builder){
	int error=acpi_description_collect_drivers(builder);
	if(!error)error=acpi_description_collect_platform(builder);
	if(!error)error=acpi_description_seal(builder);
	return error;
}

acpi_snapshot*acpi_generate_physical(size_t*objects){
	acpi_description_builder*builder=physical_builder();
	if(!builder)EPRET(ENOMEM);
	acpi_snapshot*snapshot=NULL;
	int error=collect_physical(builder);
	if(!error&&!(snapshot=acpi_arm_generate(builder)))error=errno?:EINVAL;
	if(objects)*objects=acpi_description_count(builder);
	acpi_description_destroy(builder);
	if(error)EPRET(error);
	return snapshot;
}

int acpi_publish_generated(acpi_description_builder*builder){
	if(!builder)return EINVAL;
	acpi_snapshot*snapshot=acpi_arm_generate(builder);
	/* The previous complete set stays published when the generation fails. */
	if(!snapshot)return errno?:EINVAL;
	int error=acpi_snapshot_publish(snapshot);
	acpi_snapshot_unref(snapshot);
	return error;
}

int acpi_generate_boot_source(void){
	acpi_snapshot*published=acpi_snapshot_get(NULL);
	if(published){
		acpi_snapshot_unref(published);
		return 0;
	}
	acpi_description_builder*builder=physical_builder();
	if(!builder)return errno?:ENOMEM;
	int error=collect_physical(builder);
	size_t objects=acpi_description_count(builder);
	if(!error)error=acpi_publish_generated(builder);
	acpi_description_destroy(builder);
	if(!error){
		acpi_snapshot*snapshot=acpi_snapshot_get(NULL);
		if(snapshot){
			log_info(
				"generated ARM ACPI source: objects=%zu reclaim=%zu NVS=%zu",objects,
				acpi_snapshot_size(snapshot,ACPI_REGION_RECLAIM),acpi_snapshot_size(snapshot,ACPI_REGION_NVS)
			);
			acpi_snapshot_unref(snapshot);
		}
	}
	return error;
}
