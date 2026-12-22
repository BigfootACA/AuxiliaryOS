/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"console-private.h"
#include"keyboard-route.h"
#include"../call-private.h"
#include<kernel/task/poll.h>
#include<kernel/tty/tty.h>

#ifdef CONFIG_SELFTEST
efi_console_route_test_hook efi_console_test_route_hook;
#endif

int efi_console_bind_input(efi_execution*image){
	efi_domain*domain=image->domain;
	if(image->console_input)return EBUSY;
	file*stream=fd_get(EFI_CONSOLE_FD_INPUT);
	if(!stream)return 0;
	if(!pty_is_slave(stream)){file_unref(stream);return 0;}
	efi_console_state*state=efi_provider_state(domain,EFI_PROVIDER_CONSOLE);
	if(!state||!state->standard_input){file_unref(stream);return ENODEV;}
	efi_console_device*device=zalloc(sizeof(*device));
	if(!device){file_unref(stream);return ENOMEM;}
	device->state=state;
	device->source=EFI_CONSOLE_SOURCE_STANDARD_INPUT;
	device->stream=stream;
	device->present=true;
	mutex_init(&device->input_lock,"efi-owner-input");
	spinlock_init(&device->key_lock);
	efi_key_notifications_init(&device->notifications,domain);
	mutex_lock_uninterruptible(&state->devices_lock);
	if(!efi_event_live(domain)){
		mutex_unlock(&state->devices_lock);
		file_unref(stream);
		free(device);
		return ECANCELED;
	}
	for(unsigned i=0;i<EFI_CONSOLE_WAIT_COUNT;i++)device->wait_events[i]=state->standard_input->wait_events[i];
	list_obj_add(&state->inputs,&device->node);
	spinlock_lock(&domain->event_lock);
	image->console_input=device;
	spinlock_unlock(&domain->event_lock);
	mutex_unlock(&state->devices_lock);
	int result=efi_console_worker_start(state);
	if(result){efi_console_unbind_input(image);return result;}
	efi_console_rx_wake(state);
	return 0;
}

void efi_console_unbind_input(efi_execution*image){
	efi_console_device*device=image->console_input;
	if(!device)return;
	efi_console_state*state=device->state;
	mutex_lock_uninterruptible(&state->devices_lock);
	spinlock_lock(&image->domain->event_lock);
	image->console_input=NULL;
	spinlock_unlock(&image->domain->event_lock);
	list_obj_strip(&state->inputs,&device->node);
	mutex_unlock(&state->devices_lock);
	mutex_lock_uninterruptible(&device->input_lock);
	file*stream=device->stream;
	device->stream=NULL;
	__atomic_store_n(&device->stream_ready,false,__ATOMIC_RELEASE);
	__atomic_store_n(&device->present,false,__ATOMIC_RELEASE);
	__atomic_store_n(&device->input_error,true,__ATOMIC_RELEASE);
	mutex_unlock(&device->input_lock);
	efi_console_notifications_clear(device);
	file_unref(stream);
	free(device);
}

/* Called after stopping the worker, with devices_lock held. Images own the allocations. */
void efi_console_quiesce_inputs(efi_console_state*state){
	for(list*l=list_first(state->inputs);l;l=list_next(l)){
		container_val(device,l,efi_console_device,node);
		mutex_lock_uninterruptible(&device->input_lock);
		file*stream=device->stream;
		device->stream=NULL;
		__atomic_store_n(&device->stream_ready,false,__ATOMIC_RELEASE);
		__atomic_store_n(&device->present,false,__ATOMIC_RELEASE);
		__atomic_store_n(&device->input_error,true,__ATOMIC_RELEASE);
		mutex_unlock(&device->input_lock);
		file_unref(stream);
		efi_console_notifications_clear(device);
	}
}

efi_console_device*efi_console_select_input(efi_console_device*device){
	if(device!=device->state->standard_input)return device;
	task*owner=task_current();
	if(!owner||!owner->exec_binding||owner->exec_binding->ops!=&efi_execution_ops)return device;
	efi_execution*image=container_of(owner->exec_binding,efi_execution,binding);
	if(image->domain!=device->state->domain||!image->console_input)return device;
	return image->console_input;
}

static bool input_ready(efi_console_device*device){
	return __atomic_load_n(&device->key_count,__ATOMIC_ACQUIRE)||
		!__atomic_load_n(&device->present,__ATOMIC_ACQUIRE)||
		__atomic_load_n(&device->input_error,__ATOMIC_ACQUIRE)||
		__atomic_load_n(&device->stream_ready,__ATOMIC_ACQUIRE);
}

bool efi_console_input_ready(void*context){
	return input_ready(efi_console_select_input(context));
}

static void publish_keys(efi_console_device*device,const efi_key_data*keys,unsigned count){
	for(unsigned i=0;i<count;i++){
		spinlock_lock(&device->key_lock);
		unsigned queued=device->key_count;
		if(queued==EFI_CONSOLE_KEY_CAPACITY){
			if(device->key_dropped!=UINT64_MAX)device->key_dropped++;
			__atomic_store_n(&device->input_error,true,__ATOMIC_RELEASE);
		}else{
			device->keys[(device->key_head+queued)%EFI_CONSOLE_KEY_CAPACITY]=keys[i];
			__atomic_store_n(&device->key_count,queued+1,__ATOMIC_RELEASE);
		}
		spinlock_unlock(&device->key_lock);
		efi_console_notify_key(device,&keys[i]);
	}
	if(input_ready(device))for(efi_console_wait_kind wait=0;wait<EFI_CONSOLE_WAIT_COUNT;wait++)
		if(device->wait_events[wait])(void)efi_event_signal_pin(device->state->domain,device->wait_events[wait]);
}

void efi_console_route_key(efi_domain*domain,const efi_key_data*key){
	if(!domain||!key||!efi_event_live(domain))return;
	if(!key->key.scan_code&&!key->key.unicode_char)return;
	efi_domain*domains[EFI_PROVIDER_ARGUMENTS_MAX];
	uint64_t cursor=0,next=0;
	do{
		size_t count=efi_domain_list_get(domains,ARRAYLEN(domains),cursor,&next);
		for(size_t i=0;i<count;i++){
			efi_domain*target=domains[i];
			efi_provider_instance*instance=efi_provider_call_get(target,
				EFI_PROVIDER_CONSOLE,EFI_PROVIDER_CALL_INVOKE);
			if(instance){
				efi_console_state*state=instance->state;
				mutex_lock_uninterruptible(&state->devices_lock);
				efi_console_device*device=state->standard_input;
				/* The source Runtime always gets its own keys; others only while redirected. */
				if(device&&(target==domain||device->bound_endpoint)&&efi_event_live(target)){
#ifdef CONFIG_SELFTEST
					if(efi_console_test_route_hook)
						efi_console_test_route_hook(target,device);
#endif
					mutex_lock_uninterruptible(&device->input_lock);
					if(device->present&&efi_event_live(target))publish_keys(device,key,1);
					mutex_unlock(&device->input_lock);
				}
				mutex_unlock(&state->devices_lock);
				efi_provider_call_put(target,instance);
			}
			efi_domain_unref(target);
		}
		cursor=next;
	}while(cursor);
}

void efi_console_process_input(efi_console_device*device,uint64_t now){
	mutex_lock_uninterruptible(&device->input_lock);
	if(device->stream){
		bool ready=(file_poll(device->stream,NULL)&(POLLIN|POLLHUP|POLLERR))!=0;
		__atomic_store_n(&device->stream_ready,ready,__ATOMIC_RELEASE);
		efi_key_data keys[EFI_TERMINAL_KEY_EMIT_LIMIT];
		spinlock_lock(&device->key_lock);
		unsigned count=efi_terminal_key_expire(&device->decoder,now,keys);
		spinlock_unlock(&device->key_lock);
		publish_keys(device,keys,count);
		mutex_unlock(&device->input_lock);
		return;
	}
	tty_rx_state status;
	if(tty_rx_status(device->keys_rx,&status)){
		mutex_unlock(&device->input_lock);
		return;
	}
	if(status.disconnected||status.dropped!=device->rx_dropped){
		spinlock_lock(&device->key_lock);
		device->rx_dropped=status.dropped;
		__atomic_store_n(&device->input_error,true,__ATOMIC_RELEASE);
		spinlock_unlock(&device->key_lock);
		if(status.disconnected)__atomic_store_n(&device->present,false,__ATOMIC_RELEASE);
	}
	uint8_t bytes[128];
	size_t read=0;
	while(!tty_rx_read(device->keys_rx,bytes,sizeof(bytes),&read)&&read){
		for(size_t i=0;i<read;i++){
			efi_key_data keys[EFI_TERMINAL_KEY_EMIT_LIMIT];
			spinlock_lock(&device->key_lock);
			unsigned count=efi_terminal_key_feed(&device->decoder,bytes[i],now,keys);
			spinlock_unlock(&device->key_lock);
			publish_keys(device,keys,count);
		}
	}
	efi_key_data expired[EFI_TERMINAL_KEY_EMIT_LIMIT];
	spinlock_lock(&device->key_lock);
	unsigned count=efi_terminal_key_expire(&device->decoder,now,expired);
	spinlock_unlock(&device->key_lock);
	publish_keys(device,expired,count);
	mutex_unlock(&device->input_lock);
}

static efi_status reset_input(efi_console_device*device){
	if(!__atomic_load_n(&device->present,__ATOMIC_ACQUIRE))return EFI_DEVICE_ERROR;
	if(!device->keys_rx&&device->source!=EFI_CONSOLE_SOURCE_STANDARD_INPUT)return EFI_DEVICE_ERROR;
	mutex_lock_uninterruptible(&device->input_lock);
	spinlock_lock(&device->key_lock);
	int r=0;
	if(device->keys_rx)r=tty_rx_reset(device->keys_rx);
	device->key_head=0;
	device->rx_dropped=device->key_dropped=0;
	efi_terminal_key_reset(&device->decoder);
	__atomic_store_n(&device->key_count,0,__ATOMIC_RELEASE);
	__atomic_store_n(&device->input_error,false,__ATOMIC_RELEASE);
	spinlock_unlock(&device->key_lock);
	mutex_unlock(&device->input_lock);
	return r?EFI_DEVICE_ERROR:EFI_SUCCESS;
}

static void read_stream(efi_console_device*device){
	mutex_lock_uninterruptible(&device->input_lock);
	if(device->stream){
		uint8_t bytes[128];
		size_t count=0;
		poll_mask_t ready=file_poll(device->stream,NULL);
		/* PTY reads must run in the foreground EFI task, not the console worker. */
		if(!__atomic_load_n(&device->key_count,__ATOMIC_ACQUIRE)&&(ready&(POLLIN|POLLHUP|POLLERR))){
			int r=file_read(device->stream,bytes,sizeof(bytes),&count);
			if((r&&r!=EAGAIN)||(!r&&!count))
				__atomic_store_n(&device->input_error,true,__ATOMIC_RELEASE);
			uint64_t now=timer_read_milliseconds();
			for(size_t i=0;i<count;i++){
				efi_key_data keys[EFI_TERMINAL_KEY_EMIT_LIMIT];
				spinlock_lock(&device->key_lock);
				unsigned emitted=efi_terminal_key_feed(&device->decoder,bytes[i],now,keys);
				spinlock_unlock(&device->key_lock);
				publish_keys(device,keys,emitted);
			}
		}
		ready=file_poll(device->stream,NULL);
		__atomic_store_n(&device->stream_ready,(ready&(POLLIN|POLLHUP|POLLERR))!=0,__ATOMIC_RELEASE);
	}
	mutex_unlock(&device->input_lock);
}

static efi_status read_key(efi_console_device*device,uintn_t address,bool extended){
	efi_domain*domain=device->state->domain;
	size_t size=extended?sizeof(efi_key_data):sizeof(efi_input_key);
	if(!efi_service_protocol_output(domain->mm,address,size))return EFI_INVALID_PARAMETER;
	read_stream(device);
	efi_key_data key={0};
	efi_status status=EFI_SUCCESS;
	spinlock_lock(&device->key_lock);
	if(device->input_error||!__atomic_load_n(&device->present,__ATOMIC_ACQUIRE)){
		__atomic_store_n(&device->input_error,false,__ATOMIC_RELEASE);
		status=EFI_DEVICE_ERROR;
	}else if(!device->key_count)status=EFI_NOT_READY;
	else{
		key=device->keys[device->key_head];
		device->key_head=(device->key_head+1)%EFI_CONSOLE_KEY_CAPACITY;
		__atomic_store_n(&device->key_count,device->key_count-1,__ATOMIC_RELEASE);
	}
	spinlock_unlock(&device->key_lock);
	if(!extended&&(key.state.shift&(EFI_LEFT_CONTROL_PRESSED|EFI_RIGHT_CONTROL_PRESSED))){
		if(key.key.unicode_char>=L'a'&&key.key.unicode_char<=L'z')key.key.unicode_char=key.key.unicode_char-L'a'+1;
		else if(key.key.unicode_char>=L'A'&&key.key.unicode_char<=L'Z')key.key.unicode_char=key.key.unicode_char-L'A'+1;
	}
	/* UART terminals cannot identify physical modifier/toggle state; valid bits stay clear. */
	if(status==EFI_SUCCESS){
		if(mm_copy_to_user(domain->mm,address,extended?(void*)&key:(void*)&key.key,size))return EFI_INVALID_PARAMETER;
	}
	return status;
}

efi_status efi_console_input(efi_console_device*device,efi_console_method method,const uint64_t*args){
	device=efi_console_select_input(device);
	switch(method){
		case EFI_CONSOLE_INPUT_RESET:case EFI_CONSOLE_INPUT_EX_RESET:return reset_input(device);
		case EFI_CONSOLE_INPUT_READ:return read_key(device,args[1],false);
		case EFI_CONSOLE_INPUT_EX_READ:return read_key(device,args[1],true);
		case EFI_CONSOLE_INPUT_SET_STATE:{
			efi_key_toggle_state toggle;
			if(mm_copy_from_user(device->state->domain->mm,&toggle,args[1],sizeof(toggle)))return EFI_INVALID_PARAMETER;
			/* A byte-stream terminal has no controllable keyboard LEDs or exposed modifier-only events. */
			return EFI_UNSUPPORTED;
		}
		case EFI_CONSOLE_INPUT_REGISTER_NOTIFY:return efi_console_register_key(device,args);
		case EFI_CONSOLE_INPUT_UNREGISTER_NOTIFY:return efi_console_unregister_key(device,args[1]);
		default:return EFI_UNSUPPORTED;
	}
}
