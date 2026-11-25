/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"input-private.h"
#include"keyboard-map.h"
#include"../console/keyboard-route.h"

#define EFI_KEYBOARD_TOGGLE_MASK (EFI_TOGGLE_STATE_VALID|EFI_KEY_STATE_EXPOSED|EFI_SCROLL_LOCK_ACTIVE|EFI_NUM_LOCK_ACTIVE|EFI_CAPS_LOCK_ACTIVE)

static efi_key_toggle_state led_toggle(const input_stream_state*state){
	efi_key_toggle_state toggle=EFI_TOGGLE_STATE_VALID;
	if(state->leds[LED_CAPSL/64U]&BIT(LED_CAPSL%64U))toggle|=EFI_CAPS_LOCK_ACTIVE;
	if(state->leds[LED_NUML/64U]&BIT(LED_NUML%64U))toggle|=EFI_NUM_LOCK_ACTIVE;
	if(state->leds[LED_SCROLLL/64U]&BIT(LED_SCROLLL%64U))toggle|=EFI_SCROLL_LOCK_ACTIVE;
	return toggle;
}

bool efi_input_keyboard_initialize(efi_input_device*device){
	bool keyboard=false;
	for(unsigned code=0;code<=KEY_MAX;code++)if(efi_input_record_key(&device->record,code)&&efi_keyboard_code_supported(code)){
		keyboard=true;
		break;
	}
	device->toggle=led_toggle(&device->sample);
	device->modifiers=efi_keyboard_modifiers(&device->sample);
	return device->keyboard=keyboard;
}

void efi_input_keyboard_resync(efi_input_device*device){
	device->key_head=0;
	device->compose_next=0;
	__atomic_store_n(&device->key_count,0,__ATOMIC_RELEASE);
	__atomic_store_n(&device->basic_count,0,__ATOMIC_RELEASE);
	device->modifiers=efi_keyboard_modifiers(&device->sample);
}

static void publish_key(efi_input_device*device,const efi_key_data*key){
	unsigned count=device->key_count;
	if(count==EFI_INPUT_KEY_CAPACITY){
		efi_input_keyboard_resync(device);
		__atomic_store_n(&device->keyboard_error,true,__ATOMIC_RELEASE);
		count=0;
	}
	device->keys[(device->key_head+count)%EFI_INPUT_KEY_CAPACITY]=*key;
	__atomic_store_n(&device->key_count,count+1,__ATOMIC_RELEASE);
	bool complete=key->key.scan_code||key->key.unicode_char;
	if(complete)__atomic_store_n(&device->basic_count,device->basic_count+1,__ATOMIC_RELEASE);
	if(efi_key_notifications_emit(&device->notifications,key)!=EFI_SUCCESS)
		__atomic_store_n(&device->keyboard_error,true,__ATOMIC_RELEASE);
	efi_input_signal(device,EFI_INPUT_INTERFACE_EXTENDED);
	if(complete)efi_input_signal(device,EFI_INPUT_INTERFACE_BASIC);
	efi_console_route_key(device->state->domain,key);
}

void efi_input_keyboard_event(efi_input_device*device,const input_event_data*event){
	if(!device->keyboard||event->sequence<device->reset_sequence[EFI_INPUT_INTERFACE_BASIC])return;
	if(event->type==EV_LED){
		efi_key_toggle_state toggle=led_toggle(&device->sample);
		device->toggle=toggle|(device->toggle&EFI_KEY_STATE_EXPOSED);
		return;
	}
	if(event->type!=EV_KEY||event->code>KEY_MAX||event->value<0||event->value>2)return;
	device->modifiers=efi_keyboard_modifiers(&device->sample);
	efi_key_data key={0};
	bool partial=efi_keyboard_modifier(event->code);
	efi_key_toggle_state lock=0;
	if(event->code==KBD_KEY_CAPS_LOCK)lock=EFI_CAPS_LOCK_ACTIVE;
	else if(event->code==KBD_KEY_NUM_LOCK)lock=EFI_NUM_LOCK_ACTIVE;
	else if(event->code==KBD_KEY_SCROLL_LOCK)lock=EFI_SCROLL_LOCK_ACTIVE;
	if(lock){
		if(event->value==1)device->toggle^=lock;
		partial=true;
	}
	if(partial){
		if(event->value==2||!(device->toggle&EFI_KEY_STATE_EXPOSED))return;
	}else{
		if(!event->value)return;
		bool shift=device->modifiers&(EFI_LEFT_SHIFT_PRESSED|EFI_RIGHT_SHIFT_PRESSED);
		if(efi_input_layout_key(device,event->code,event->value==2,&key.key)){
			if(!key.key.unicode_char&&!key.key.scan_code)return;
		}else if(!efi_keyboard_translate(event->code,shift,device->toggle&EFI_CAPS_LOCK_ACTIVE,device->toggle&EFI_NUM_LOCK_ACTIVE,&key.key))return;
	}
	key.state.shift=device->modifiers;
	key.state.toggle=device->toggle;
	publish_key(device,&key);
}

static efi_status read_key(efi_input_device*device,uintn_t output,bool extended){
	mm_struct*mm=device->state->domain->mm;
	size_t size=extended?sizeof(efi_key_data):sizeof(efi_input_key);
	if(!efi_service_protocol_output(mm,output,size))return EFI_INVALID_PARAMETER;
	if(device->keyboard_error){
		__atomic_store_n(&device->keyboard_error,false,__ATOMIC_RELEASE);
		return EFI_DEVICE_ERROR;
	}
	unsigned skipped=0,count=device->key_count;
	efi_key_data key={.state={device->modifiers,device->toggle}};
	while(skipped<count){
		key=device->keys[(device->key_head+skipped)%EFI_INPUT_KEY_CAPACITY];
		if(extended||key.key.scan_code||key.key.unicode_char)break;
		skipped++;
	}
	if(skipped==count){
		if(extended){
			key=(efi_key_data){.state={device->modifiers,device->toggle}};
			if(mm_copy_to_user(mm,output,&key,sizeof(key)))return EFI_INVALID_PARAMETER;
		}
		return EFI_NOT_READY;
	}
	efi_input_key basic=key.key;
	if(!extended&&(key.state.shift&(EFI_LEFT_CONTROL_PRESSED|EFI_RIGHT_CONTROL_PRESSED))){
		if(basic.unicode_char>=L'a'&&basic.unicode_char<=L'z')basic.unicode_char=basic.unicode_char-L'a'+1;
		else if(basic.unicode_char>=L'A'&&basic.unicode_char<=L'Z')basic.unicode_char=basic.unicode_char-L'A'+1;
	}
	if(mm_copy_to_user(mm,output,extended?(void*)&key:(void*)&basic,size))return EFI_INVALID_PARAMETER;
	device->key_head=(device->key_head+skipped+1)%EFI_INPUT_KEY_CAPACITY;
	__atomic_store_n(&device->key_count,count-skipped-1,__ATOMIC_RELEASE);
	if(key.key.scan_code||key.key.unicode_char)__atomic_store_n(&device->basic_count,device->basic_count-1,__ATOMIC_RELEASE);
	return EFI_SUCCESS;
}

efi_status efi_input_keyboard_pop(efi_input_state*state,efi_key_data*key){
	if(!state||!key)return EFI_INVALID_PARAMETER;
	mutex_lock_uninterruptible(&state->devices_lock);
	efi_status status=EFI_NOT_READY;
	for(list*l=list_first(state->devices);l;l=list_next(l)){
		container_val(device,l,efi_input_device,node);
		if(!__atomic_load_n(&device->keyboard,__ATOMIC_ACQUIRE)||
			!__atomic_load_n(&device->present,__ATOMIC_ACQUIRE))continue;
		mutex_lock_uninterruptible(&device->lock);
		unsigned count=__atomic_load_n(&device->key_count,__ATOMIC_ACQUIRE);
		if(!count)status=EFI_NOT_READY;
		else if(__atomic_load_n(&device->keyboard_error,__ATOMIC_ACQUIRE)){
			__atomic_store_n(&device->keyboard_error,false,__ATOMIC_RELEASE);
			status=EFI_DEVICE_ERROR;
		}
		else{
			*key=device->keys[device->key_head];
			device->key_head=(device->key_head+1)%EFI_INPUT_KEY_CAPACITY;
			__atomic_store_n(&device->key_count,count-1,__ATOMIC_RELEASE);
			unsigned basic=__atomic_load_n(&device->basic_count,__ATOMIC_ACQUIRE);
			if((key->key.scan_code||key->key.unicode_char)&&basic)
				__atomic_store_n(&device->basic_count,basic-1,__ATOMIC_RELEASE);
			status=EFI_SUCCESS;
		}
		mutex_unlock(&device->lock);
		if(status!=EFI_NOT_READY)break;
	}
	mutex_unlock(&state->devices_lock);
	return status;
}

void efi_input_wake_waiters(efi_input_state*state){
	if(!state)return;
	__atomic_add_fetch(&state->key_generation,1,__ATOMIC_RELEASE);
	wait_queue_wake_all(&state->worker_wait);
}

void efi_input_keyboard_flush(efi_input_state*state){
	if(!state)return;
	mutex_lock_uninterruptible(&state->devices_lock);
	for(list*l=list_first(state->devices);l;l=list_next(l)){
		container_val(device,l,efi_input_device,node);
		if(!__atomic_load_n(&device->keyboard,__ATOMIC_ACQUIRE)||
			!__atomic_load_n(&device->present,__ATOMIC_ACQUIRE))continue;
		mutex_lock_uninterruptible(&device->lock);
		device->key_head=0;
		__atomic_store_n(&device->key_count,0,__ATOMIC_RELEASE);
		__atomic_store_n(&device->basic_count,0,__ATOMIC_RELEASE);
		__atomic_store_n(&device->keyboard_error,false,__ATOMIC_RELEASE);
		mutex_unlock(&device->lock);
	}
	mutex_unlock(&state->devices_lock);
}

static efi_status set_state(efi_input_device*device,uintn_t address){
	efi_key_toggle_state toggle;
	if(mm_copy_from_user(device->state->domain->mm,&toggle,address,sizeof(toggle)))return EFI_INVALID_PARAMETER;
	if(!(toggle&EFI_TOGGLE_STATE_VALID)||(toggle&~EFI_KEYBOARD_TOGGLE_MASK))return EFI_INVALID_PARAMETER;
	static const struct toggle_led{
		unsigned code;
		efi_key_toggle_state bit;
	}leds[]={
		{LED_CAPSL,EFI_CAPS_LOCK_ACTIVE},{LED_NUML,EFI_NUM_LOCK_ACTIVE},{LED_SCROLLL,EFI_SCROLL_LOCK_ACTIVE},
	};
	if(input_endpoint_state_get(device->endpoint,&device->reset_sample)||device->reset_sample.disconnected)return EFI_DEVICE_ERROR;
	unsigned changed=0;
	for(unsigned i=0;i<ARRAY_SIZE(leds);i++){
		if(!(device->record.ledbit[leds[i].code/64U]&BIT(leds[i].code%64U)))continue;
		int r=input_endpoint_output(device->endpoint,EV_LED,leds[i].code,!!(toggle&leds[i].bit));
		if(r){
			for(unsigned previous=0;previous<i;previous++)if(changed&BIT(previous)){
				bool value=device->reset_sample.leds[leds[previous].code/64U]&BIT(leds[previous].code%64U);
				(void)input_endpoint_output(device->endpoint,EV_LED,leds[previous].code,value);
			}
			return r==ENOTSUP?EFI_UNSUPPORTED:EFI_DEVICE_ERROR;
		}
		changed|=BIT(i);
	}
	device->toggle=toggle;
	return EFI_SUCCESS;
}

efi_status efi_input_keyboard(efi_input_device*device,efi_input_method method,const uint64_t*args){
	switch(method){
		case EFI_INPUT_BASIC_RESET:return efi_input_reset_interface(device,EFI_INPUT_INTERFACE_BASIC);
		case EFI_INPUT_EXTENDED_RESET:return efi_input_reset_interface(device,EFI_INPUT_INTERFACE_EXTENDED);
		case EFI_INPUT_BASIC_READ:return read_key(device,args[1],false);
		case EFI_INPUT_EXTENDED_READ:return read_key(device,args[1],true);
		case EFI_INPUT_EXTENDED_SET_STATE:return set_state(device,args[1]);
		case EFI_INPUT_EXTENDED_REGISTER_NOTIFY:return efi_key_notifications_register(&device->notifications,args);
		case EFI_INPUT_EXTENDED_UNREGISTER_NOTIFY:return efi_key_notifications_unregister(&device->notifications,args[1]);
		default:return EFI_UNSUPPORTED;
	}
}
