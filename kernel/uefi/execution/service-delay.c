/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"service-delay.h"
#include"execution-private.h"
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

bool efi_service_delay_continue(efi_execution*image,efi_status*status){
	efi_domain*domain=image->domain;
	uint64_t deadline=image->continuation.deadline;
	for(;;){
		if(!efi_event_live(domain)||signal_pending(task_current())){
			*status=EFI_ABORTED;
			return true;
		}
		uint64_t now=0;
		if(!efi_event_now(&now)){
			*status=EFI_DEVICE_ERROR;
			return true;
		}
		if(now>=deadline){
			*status=EFI_SUCCESS;
			return true;
		}
		bool irq_enabled=true;
#if defined(HAVE_cpu_context_aarch64)
		irq_enabled=!image->arm64_cpu.exception_depth&&!(image->arm64_cpu.registers[ARM64_EMULATED_DAIF]&ARM64_EMULATED_IRQ_MASK);
#endif
		spinlock_lock(&domain->event_lock);
		efi_event_pump_locked(domain,now);
		if(efi_event_dispatch_ready_enabled_locked(domain,(uintn_t)image,irq_enabled)){
			spinlock_unlock(&domain->event_lock);
			return false;
		}
		if(domain->callback_owner==(uintn_t)image&&!domain->callback_active)domain->callback_owner=0;
		uint64_t remaining=deadline-now;
		if(remaining>2*EFI_DELAY_UNITS_PER_MS){
			uint64_t delay=MIN(remaining/EFI_DELAY_UNITS_PER_MS-1,UINT64_C(10));
			int error=sched_handoff_wait(&domain->event_wait,&domain->event_lock,NULL,delay);
			spinlock_unlock(&domain->event_lock);
			if(error&&error!=ETIMEDOUT){
				*status=error==EINTR?EFI_ABORTED:EFI_DEVICE_ERROR;
				return true;
			}
		}else{
			spinlock_unlock(&domain->event_lock);
			cpu_relax();
		}
	}
}

efi_status efi_service_delay_begin(efi_execution*image,task*owner,uint64_t microseconds){
	if(!image||!owner)return EFI_INVALID_PARAMETER;
	if(!microseconds)return efi_service_stall(image->domain,owner,0);
	if(image->continuation.type!=EFI_EVENT_CONTINUE_NONE)return EFI_ACCESS_DENIED;
	uint64_t now=0,deadline=0,frequency=timer_read_freq();
	if(!frequency||!efi_event_now(&now))return EFI_DEVICE_ERROR;
	if(!efi_delay_deadline(now,microseconds,frequency,&deadline))return EFI_INVALID_PARAMETER;
	image->continuation=(efi_event_continuation){.type=EFI_EVENT_CONTINUE_DELAY,.deadline=deadline};
	efi_status status=EFI_NOT_READY;
	if(efi_service_delay_continue(image,&status))memzero(&image->continuation,sizeof(image->continuation));
	return status;
}
