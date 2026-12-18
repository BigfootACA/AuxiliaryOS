/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"retained-state.h"
#include"../../lib/time-conversion.h"

efi_status efi_retained_now(const efi_retained_clock*clock,uint64_t counter,efi_time*value){
	if(!clock||!value)return EFI_INVALID_PARAMETER;
	if(!clock->valid)return clock->status==EFI_SUCCESS?EFI_UNSUPPORTED:clock->status;
	if(!clock->frequency||!clock->counter_mask)return EFI_UNSUPPORTED;
	uint64_t ticks=(counter-clock->counter)&clock->counter_mask;
	uint64_t seconds=ticks/clock->frequency;
	uint64_t nanos=(ticks%clock->frequency)*UINT64_C(1000000000)/clock->frequency;
	if(clock->utc.tv_nsec<0||clock->utc.tv_nsec>=1000000000||seconds>INT64_MAX)return EFI_DEVICE_ERROR;
	nanos+=(uint64_t)clock->utc.tv_nsec;
	seconds+=nanos/UINT64_C(1000000000);
	if(seconds>INT64_MAX||clock->utc.tv_sec>INT64_MAX-(int64_t)seconds)return EFI_DEVICE_ERROR;
	timespec now={.tv_sec=clock->utc.tv_sec+(int64_t)seconds,.tv_nsec=nanos%UINT64_C(1000000000)};
	return efi_time_from_timespec(&now,clock->timezone,clock->daylight,value)?EFI_SUCCESS:EFI_DEVICE_ERROR;
}

efi_status efi_retained_get_time(efi_retained_state*state,efi_time*value,efi_time_capabilities*caps){
	if(!value)return EFI_INVALID_PARAMETER;
	if(!state->clock.valid)return efi_retained_now(&state->clock,0,value);
	uint64_t counter;
	if(!efi_clock_counter_read(state->clock.counter_source,&counter))return EFI_DEVICE_ERROR;
	efi_status status=efi_retained_now(&state->clock,counter,value);
	if(status==EFI_SUCCESS&&caps)*caps=state->clock.capabilities;
	return status;
}

/* The OS owns the clock after ExitBootServices. Re-anchor the snapshot so
 * every later GetTime, physical or virtual, continues from the time it set. */
efi_status efi_retained_set_time(efi_retained_state*state,const efi_time*value){
	efi_retained_clock*clock=&state->clock;
	timespec utc;
	uint64_t counter;
	if(!value||!efi_time_to_timespec(value,&utc))return EFI_INVALID_PARAMETER;
	if(!clock->frequency||!clock->counter_mask)return EFI_DEVICE_ERROR;
	if(!efi_clock_counter_read(clock->counter_source,&counter))return EFI_DEVICE_ERROR;
	clock->utc=utc;
	clock->counter=counter&clock->counter_mask;
	clock->timezone=value->timezone;
	clock->daylight=value->daylight;
	clock->capabilities.resolution=1;
	clock->status=EFI_SUCCESS;
	clock->valid=true;
	return EFI_SUCCESS;
}

efi_status efi_retained_get_alarm(efi_retained_state*state,bool*enabled,bool*pending,efi_time*value){
	if(!enabled||!pending||!value)return EFI_INVALID_PARAMETER;
	if(!state->clock.alarm_valid)return EFI_UNSUPPORTED;
	*enabled=state->clock.alarm_enabled;
	*pending=state->clock.alarm_pending;
	*value=state->clock.alarm;
	return EFI_SUCCESS;
}
