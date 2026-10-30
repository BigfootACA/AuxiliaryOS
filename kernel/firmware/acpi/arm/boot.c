/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "acpi-tables"
#include"generate-private.h"
#include<kernel/core/log.h>

acpi_snapshot*acpi_generate_physical(size_t*objects){
	const acpi_description_context context={.view=ACPI_RESOURCE_VIEW_PHYSICAL,.generation=1,.major=6,.minor=6};
	acpi_description_builder*builder=acpi_description_create(&context);
	if(!builder)EPRET(ENOMEM);
	acpi_snapshot*snapshot=NULL;
	int error=acpi_description_collect_drivers(builder);
	if(!error)error=acpi_description_collect_platform(builder);
	if(!error)error=acpi_description_seal(builder);
	if(!error&&!(snapshot=acpi_arm_generate(builder)))error=errno?:EINVAL;
	if(objects)*objects=acpi_description_count(builder);
	acpi_description_destroy(builder);
	if(error)EPRET(error);
	return snapshot;
}

int acpi_generate_boot_source(void){
	acpi_snapshot*snapshot=acpi_snapshot_get(NULL);
	if(snapshot){
		acpi_snapshot_unref(snapshot);
		return 0;
	}
	size_t objects=0;
	if(!(snapshot=acpi_generate_physical(&objects)))return errno?:EINVAL;
	int error=acpi_snapshot_publish(snapshot);
	if(!error)log_info(
		"generated ARM ACPI source: objects=%zu reclaim=%zu NVS=%zu",objects,
		acpi_snapshot_size(snapshot,ACPI_REGION_RECLAIM),acpi_snapshot_size(snapshot,ACPI_REGION_NVS)
	);
	acpi_snapshot_unref(snapshot);
	return error;
}
