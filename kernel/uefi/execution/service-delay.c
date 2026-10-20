/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"service-delay.h"
#include"../domain/event-private.h"
#include"../lib/delay-deadline.h"
#include<kernel/time/timer.h>
#include<kernel/task/signal.h>
#include<kernel/task/handoff.h>
#include<platform.h>

efi_status efi_service_stall(efi_domain*domain,task*owner,uint64_t microseconds){
	if(!domain||!owner)return EFI_INVALID_PARAMETER;
	if(!efi_event_live(domain)||signal_pending(owner))return EFI_ABORTED;
	if(!microseconds){
		task_yield();
		return EFI_SUCCESS;
	}
	uint64_t now=0,deadline=0,frequency=timer_read_freq();
	if(!frequency||!efi_event_now(&now))return EFI_DEVICE_ERROR;
	if(!efi_delay_deadline(now,microseconds,frequency,&deadline))return EFI_INVALID_PARAMETER;
	for(;;){
		if(!efi_event_live(domain)||signal_pending(owner))return EFI_ABORTED;
		if(!efi_event_now(&now))return EFI_DEVICE_ERROR;
		if(now>=deadline)return EFI_SUCCESS;
		uint64_t remaining=deadline-now;
		if(remaining>2*EFI_DELAY_UNITS_PER_MS){
			sched_handoff_checkpoint();
			uint64_t milliseconds=remaining/EFI_DELAY_UNITS_PER_MS-1;
			task_msleep(MIN(milliseconds,UINT64_C(10)));
		}else cpu_relax();
	}
}
