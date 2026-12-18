/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"observation-private.h"
#include<errno.h>
#include<stdlib.h>
#include<kernel/core/device-snapshot.h>

/* Probes and domain attaches refused while observed get another pass. */
static void observation_end(void){
	if(device_observation_end())device_schedule_deferred_probe();
}

struct device_snapshot{
	device**devices;
	size_t count;
};

device_snapshot*device_snapshot_take(void){
	int error=device_observation_begin();
	if(error)EPRET(error);
	device_snapshot*snapshot=zalloc(sizeof(*snapshot));
	if(!snapshot){
		observation_end();
		return NULL;
	}
	errno=0;
	snapshot->devices=device_observation_copy(&snapshot->count);
	if(!snapshot->devices&&errno){
		error=errno;
		free(snapshot);
		observation_end();
		EPRET(error);
	}
	return snapshot;
}

size_t device_snapshot_count(const device_snapshot*snapshot){
	return snapshot?snapshot->count:0;
}

device*device_snapshot_at(const device_snapshot*snapshot,size_t index){
	return snapshot&&index<snapshot->count?snapshot->devices[index]:NULL;
}

void device_snapshot_release(device_snapshot*snapshot){
	if(!snapshot)return;
	free(snapshot->devices);
	free(snapshot);
	observation_end();
}
