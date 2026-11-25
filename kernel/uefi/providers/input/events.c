/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"input-private.h"
#include"keyboard-map.h"

#define EFI_INPUT_READ_BATCH 64U
#define EFI_INPUT_PROCESS_BATCHES 16U

bool efi_input_ready_basic(void*context){
	efi_input_device*device=context;
	return __atomic_load_n(&device->basic_count,__ATOMIC_ACQUIRE)||__atomic_load_n(&device->keyboard_error,__ATOMIC_ACQUIRE)||
		!__atomic_load_n(&device->present,__ATOMIC_ACQUIRE);
}

bool efi_input_ready_extended(void*context){
	efi_input_device*device=context;
	return __atomic_load_n(&device->key_count,__ATOMIC_ACQUIRE)||__atomic_load_n(&device->keyboard_error,__ATOMIC_ACQUIRE)||
		!__atomic_load_n(&device->present,__ATOMIC_ACQUIRE);
}

bool efi_input_ready_relative(void*context){
	efi_input_device*device=context;
	return __atomic_load_n(&device->relative_count,__ATOMIC_ACQUIRE)||__atomic_load_n(&device->relative_error,__ATOMIC_ACQUIRE)||
		!__atomic_load_n(&device->present,__ATOMIC_ACQUIRE);
}

bool efi_input_ready_absolute(void*context){
	efi_input_device*device=context;
	return __atomic_load_n(&device->absolute_count,__ATOMIC_ACQUIRE)||__atomic_load_n(&device->absolute_error,__ATOMIC_ACQUIRE)||
		!__atomic_load_n(&device->present,__ATOMIC_ACQUIRE);
}

void efi_input_signal(efi_input_device*device,efi_input_interface interface){
	if(device->wait_events[interface])(void)efi_event_signal_pin(device->state->domain,device->wait_events[interface]);
	if(interface==EFI_INPUT_INTERFACE_EXTENDED){
		__atomic_add_fetch(&device->state->key_generation,1,__ATOMIC_RELEASE);
		wait_queue_wake_all(&device->state->worker_wait);
	}
}

void efi_input_mark_removed(efi_input_device*device){
	if(!__atomic_exchange_n(&device->present,false,__ATOMIC_ACQ_REL))return;
	__atomic_store_n(&device->keyboard_error,true,__ATOMIC_RELEASE);
	__atomic_store_n(&device->relative_error,true,__ATOMIC_RELEASE);
	__atomic_store_n(&device->absolute_error,true,__ATOMIC_RELEASE);
	efi_protocol_remove_handle(device->state->domain,device->handle);
	for(efi_input_interface interface=0;interface<EFI_INPUT_INTERFACE_COUNT;interface++)efi_input_signal(device,interface);
}

static void apply_event(efi_input_device*device,const input_event_data*event){
	input_stream_state*sample=&device->sample;
	unsigned code=event->code;
	if(event->type==EV_KEY&&code<=KEY_MAX&&(event->value==0||event->value==1)){
		if(event->value)sample->keys[code/64U]|=BIT(code%64U);
		else sample->keys[code/64U]&=~BIT(code%64U);
	}else if(event->type==EV_LED&&code<=LED_MAX){
		if(event->value)sample->leds[code/64U]|=BIT(code%64U);
		else sample->leds[code/64U]&=~BIT(code%64U);
	}else if(event->type==EV_ABS&&code<=ABS_MAX){
		sample->absolute[code]=event->value;
		if(code==ABS_MT_SLOT&&event->value>=0&&(unsigned)event->value<sample->mt_slot_count)sample->mt_slot=(unsigned)event->value;
		if(code>=INPUT_MT_VALUE_MIN&&code<=INPUT_MT_VALUE_MAX&&sample->mt_slot<sample->mt_slot_count){
			sample->mt_values[sample->mt_slot][code-INPUT_MT_VALUE_MIN]=event->value;
			if(code==ABS_MT_TRACKING_ID)sample->mt_tracking_id[sample->mt_slot]=event->value;
		}
	}
	sample->sequence=event->sequence==UINT64_MAX?UINT64_MAX:event->sequence+1;
}

static void lost_events(efi_input_device*device){
	if(input_stream_reset(device->subscription,UINT32_MAX,
	   &device->sample)||device->sample.disconnected){
		efi_input_mark_removed(device);
		return;
	}
	for(efi_input_interface interface=0;interface<EFI_INPUT_INTERFACE_COUNT;interface++)device->reset_sequence[interface]=device->sample.sequence;
	__atomic_store_n(&device->keyboard_error,device->keyboard,__ATOMIC_RELEASE);
	__atomic_store_n(&device->relative_error,device->relative,__ATOMIC_RELEASE);
	__atomic_store_n(&device->absolute_error,device->absolute,__ATOMIC_RELEASE);
	efi_input_keyboard_resync(device);
	efi_input_pointer_resync(device);
	for(efi_input_interface interface=0;interface<EFI_INPUT_INTERFACE_COUNT;interface++)efi_input_signal(device,interface);
}

/* Caller owns the device mutex; IRQ wake callbacks never acquire it. */
void efi_input_process(efi_input_device*device){
	if(!device->subscription||!device->present)return;
	input_subscription_status status;
	if(input_stream_status(device->subscription,&status)||status.disconnected){
		efi_input_mark_removed(device);
		return;
	}
	input_event_data events[EFI_INPUT_READ_BATCH];
	for(unsigned batch=0;batch<EFI_INPUT_PROCESS_BATCHES;batch++){
		size_t read=0;
		int r=input_stream_read(device->subscription,events,ARRAY_SIZE(events),&read);
		if(r==EAGAIN)break;
		if(r){
			efi_input_mark_removed(device);
			return;
		}
		if(!read)break;
		for(size_t i=0;i<read;i++){
			if(events[i].type==EV_SYN&&events[i].code==SYN_DROPPED){
				lost_events(device);
				return;
			}
			apply_event(device,&events[i]);
			efi_input_keyboard_event(device,&events[i]);
			efi_input_pointer_event(device,&events[i]);
		}
	}
	if(!input_stream_status(device->subscription,&status)){
		if(status.disconnected)efi_input_mark_removed(device);
		else if(status.available)efi_input_wake(device->state);
	}
}

efi_status efi_input_reset_interface(efi_input_device*device,efi_input_interface interface){
	if(input_endpoint_state_get(device->endpoint,&device->reset_sample)||device->reset_sample.disconnected)return EFI_DEVICE_ERROR;
	uint64_t sequence=device->reset_sample.sequence;
	if(interface==EFI_INPUT_INTERFACE_BASIC||interface==EFI_INPUT_INTERFACE_EXTENDED){
		device->reset_sequence[EFI_INPUT_INTERFACE_BASIC]=sequence;
		device->reset_sequence[EFI_INPUT_INTERFACE_EXTENDED]=sequence;
		device->key_head=0;
		__atomic_store_n(&device->key_count,0,__ATOMIC_RELEASE);
		__atomic_store_n(&device->basic_count,0,__ATOMIC_RELEASE);
		__atomic_store_n(&device->keyboard_error,false,__ATOMIC_RELEASE);
		device->modifiers=efi_keyboard_modifiers(&device->reset_sample);
		device->compose_next=0;
	}else{
		device->reset_sequence[interface]=sequence;
		efi_input_pointer_reset(device,interface,&device->reset_sample);
	}
	return EFI_SUCCESS;
}
