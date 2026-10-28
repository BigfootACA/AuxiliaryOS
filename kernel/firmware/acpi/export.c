/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Read-only view of the ACPI table set the next OS would receive. */

#define TAG "acpi-export"
#include"acpi-private.h"
#include<kernel/firmware/acpi-generate.h>
#include<kernel/fs/sysfs.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/log.h>
#include<kernel/task/sync.h>
#if defined(__riscv)
acpi_snapshot*acpi_generate_physical(size_t*objects){(void)objects;return NULL;}
#endif

/*
 * Tables are laid out as if loaded at ACPI_EXPORT_BASE, NVS right after the
 * reclaim region, so a table's address minus the base is its file offset.
 */
#define ACPI_EXPORT_BASE 0x1000U

static mutex export_lock;
static uint8_t*export_bytes;
static size_t export_size;

static int rebuild_locked(void){
	/* A published set is what a handoff uses; otherwise build one privately. */
	acpi_snapshot*snapshot=acpi_snapshot_get();
	if(!snapshot&&!(snapshot=acpi_generate_physical(NULL)))return errno?:EINVAL;
	size_t reclaim=acpi_snapshot_size(snapshot,ACPI_REGION_RECLAIM);
	size_t nvs=acpi_snapshot_size(snapshot,ACPI_REGION_NVS);
	size_t gap=round_up(reclaim,64)-reclaim;
	uint8_t*bytes=zalloc(reclaim+gap+nvs);
	int error=bytes?0:ENOMEM;
	if(!error){
		acpi_region regions[ACPI_REGION_COUNT]={0};
		regions[ACPI_REGION_RECLAIM]=(acpi_region){.data=bytes,.size=reclaim,.physical=ACPI_EXPORT_BASE};
		regions[ACPI_REGION_NVS]=(acpi_region){
			.data=bytes+reclaim+gap,.size=nvs,.physical=ACPI_EXPORT_BASE+reclaim+gap,
		};
		error=acpi_snapshot_materialize(snapshot,regions);
	}
	acpi_snapshot_unref(snapshot);
	if(error){
		free(bytes);
		return error;
	}
	free(export_bytes);
	export_bytes=bytes;
	export_size=reclaim+gap+nvs;
	return 0;
}

static int export_get_size(void*context,size_t*size){
	(void)context;
	mutex_lock_uninterruptible(&export_lock);
	int error=export_bytes?0:rebuild_locked();
	if(!error)*size=export_size;
	mutex_unlock(&export_lock);
	return error;
}

static int export_read(void*context,uint64_t offset,void*buffer,size_t length,size_t*done){
	(void)context;
	mutex_lock_uninterruptible(&export_lock);
	/* Each read from the start reflects the current device set. */
	int error=!offset||!export_bytes?rebuild_locked():0;
	if(!error){
		*done=offset<export_size?MIN(length,export_size-(size_t)offset):0;
		if(*done)memcpy(buffer,export_bytes+(size_t)offset,*done);
	}
	mutex_unlock(&export_lock);
	return error;
}

static const sysfs_attribute attribute={
	.path="/firmware/acpi/generated",
	.mode=0400,
	.read=export_read,
	.get_size=export_get_size,
};

static void acpi_export_initialize(void){
	mutex_init(&export_lock,"acpi-export");
	int error=sysfs_register_attribute(&attribute);
	if(error)log_warn("cannot publish generated ACPI tables: %s",strerror(error));
}
KERNEL_CONSTRUCTOR(acpi_export_initialize);
