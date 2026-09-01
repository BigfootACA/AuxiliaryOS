/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"system-monitor-private.h"
#include<errno.h>
#include<limits.h>
#include<stdlib.h>
#include<string.h>

int system_monitor_snapshot_reserve(
	system_monitor_snapshot*snapshot,size_t required
){
	system_monitor_process*processes;
	size_t capacity;
	if(!snapshot){errno=EINVAL;return -1;}
	if(required<=snapshot->process_capacity)return 0;
	capacity=snapshot->process_capacity?:SYSTEM_MONITOR_STORAGE_INITIAL_CAPACITY;
	while(capacity<required){
		if(capacity>SIZE_MAX/2U){capacity=required;break;}
		capacity*=2U;
	}
	if(capacity>SIZE_MAX/sizeof(*processes)){errno=EOVERFLOW;return -1;}
	if(!(processes=realloc(snapshot->processes,capacity*sizeof(*processes))))return -1;
	snapshot->processes=processes,snapshot->process_capacity=capacity;
	return 0;
}

void system_monitor_snapshot_reset(system_monitor_snapshot*snapshot){
	system_monitor_process*processes;
	size_t capacity;
	if(!snapshot)return;
	processes=snapshot->processes,capacity=snapshot->process_capacity;
	memset(snapshot,0,sizeof(*snapshot));
	snapshot->processes=processes,snapshot->process_capacity=capacity;
}

int system_monitor_snapshot_copy(
	system_monitor_snapshot*destination,const system_monitor_snapshot*source
){
	system_monitor_process*processes;
	size_t capacity;
	if(!destination||!source||source->process_count>source->process_capacity||
		(source->process_count&&!source->processes)){errno=EINVAL;return -1;}
	if(system_monitor_snapshot_reserve(destination,source->process_count)<0)return -1;
	processes=destination->processes,capacity=destination->process_capacity;
	*destination=*source;
	destination->processes=processes,destination->process_capacity=capacity;
	if(source->process_count)memcpy(
		destination->processes,source->processes,
		source->process_count*sizeof(source->processes[0])
	);
	return 0;
}

void system_monitor_snapshot_destroy(system_monitor_snapshot*snapshot){
	if(!snapshot)return;
	free(snapshot->processes);
	*snapshot=(system_monitor_snapshot){0};
}
