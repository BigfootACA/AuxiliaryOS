/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"wifi-private.h"
#include<kernel/core/log.h>
#include<kernel/ns/capable.h>
#include<kernel/task/task-api.h>

static efi_wifi_station*find_station_locked(
	efi_wifi_state*state,uintn_t interface,efi_wifi_child**found_child
){
	if(found_child)*found_child=NULL;
	for(list*l=list_first(state->stations);l;l=list_next(l)){
		container_val(station,l,efi_wifi_station,node);
		if(station->removed)continue;
		if(station->wifi2==interface||station->supplicant==interface||station->adapter==interface||
			station->binding==interface)return station;
		for(list*c=list_first(station->children);c;c=list_next(c)){
			container_val(child,c,efi_wifi_child,node);
			if(child->supplicant==interface){
				if(found_child)*found_child=child;
				return station;
			}
		}
	}
	return NULL;
}

static void(*child_call_hook)(void*);
static void*child_call_hook_data;

void efi_wifi_test_set_child_call_hook(void(*hook)(void*),void*data){
	__atomic_store_n(&child_call_hook_data,data,__ATOMIC_RELAXED);
	__atomic_store_n(&child_call_hook,hook,__ATOMIC_RELEASE);
}

static unsigned wifi_argument_count(unsigned method){
	static const uint8_t counts[EFI_WIFI_METHOD_COUNT]={2,2,2,5,4,4,4,4,4,3,2,2};
	return method<EFI_WIFI_METHOD_COUNT?counts[method]:0;
}

static efi_status invoke_wifi(efi_domain*domain,void*data,unsigned method,const uint64_t*args){
	efi_wifi_state*state=data;
	if(method>=EFI_WIFI_METHOD_COUNT||!args[0]||args[0]>UINTN_MAX)return EFI_INVALID_PARAMETER;
	if(method==EFI_WIFI_GET_NETWORKS||method==EFI_WIFI_CONNECT_NETWORK||method==EFI_WIFI_DISCONNECT_NETWORK||
		method==EFI_WIFI_SUPPLICANT_SET){
		/* usersns: global; UEFI Wi-Fi state is host firmware state. */
		if(!state->owner||!task_capable(state->owner,NS_CAP_NET_ADMIN))return EFI_ACCESS_DENIED;
	}
	mutex_lock_uninterruptible(&state->lock);
	if(state->stopping){
		mutex_unlock(&state->lock);
		return EFI_ABORTED;
	}
	efi_wifi_child*child=NULL;
	efi_wifi_station*station=find_station_locked(state,args[0],&child);
	if(station){
		station->refs++;
		if(child)child->refs++;
	}
	mutex_unlock(&state->lock);
	if(!station)return EFI_INVALID_PARAMETER;
	if(child){
		void(*hook)(void*)=__atomic_load_n(&child_call_hook,__ATOMIC_ACQUIRE);
		if(hook)hook(__atomic_load_n(&child_call_hook_data,__ATOMIC_RELAXED));
	}
	efi_status status=EFI_UNSUPPORTED;
	if(args[1]>UINTN_MAX&&method<=EFI_WIFI_DISCONNECT_NETWORK)status=EFI_INVALID_PARAMETER;
	else if(method==EFI_WIFI_GET_NETWORKS)status=efi_wifi_get_networks(domain,state,station,args[1]);
	else if(method==EFI_WIFI_CONNECT_NETWORK)status=efi_wifi_connect_network(domain,state,station,args[1]);
	else if(method==EFI_WIFI_DISCONNECT_NETWORK)status=efi_wifi_disconnect_network(domain,state,station,args[1]);
	else if(method<=EFI_WIFI_SUPPLICANT_GET)status=efi_wifi_supplicant_call(domain,state,station,(efi_wifi_method)method,args);
	else if(method<=EFI_WIFI_ADAPTER_TYPES)status=efi_wifi_adapter_call(domain,state,station,(efi_wifi_method)method,args);
	else if(method==EFI_WIFI_SUPPLICANT_CREATE_CHILD)status=efi_wifi_create_child(domain,station,args[1]);
	else if(method==EFI_WIFI_SUPPLICANT_DESTROY_CHILD)status=efi_wifi_destroy_child(domain,station,args[1]);
	efi_wifi_child_put(domain,state,child);
	efi_wifi_station_put(station);
	return status;
}

static int create_wifi(efi_domain*domain,void**output){
	efi_wifi_state*state=zalloc(sizeof(*state));
	if(!state)return ENOMEM;
	state->domain=domain;
	mutex_init(&state->lock,"efi-wifi");
	mutex_init(&state->discovery_lock,"efi-wifi-discovery");
	task*current=task_current();
	if(current&&current->mm)state->owner=task_get(current);
	*output=state;
	return 0;
}

static int foreground_wifi(efi_domain*domain,void*data){
	(void)domain;
	efi_wifi_state*state=data;
	mutex_lock_uninterruptible(&state->lock);
	task*current=task_current();
	if(!state->owner&&current&&current->mm)state->owner=task_get(current);
	mutex_unlock(&state->lock);
	return 0;
}

static int refresh_wifi(efi_domain*domain,void*data,efi_provider_refresh_kind kind){
	(void)kind;
	efi_wifi_state*state=data;
	return efi_wifi_discover(domain,state);
}

void efi_wifi_quiesce(efi_domain*domain,void*data){
	(void)domain;
	efi_wifi_state*state=data;
	mutex_lock_uninterruptible(&state->lock);
	__atomic_store_n(&state->stopping,true,__ATOMIC_RELEASE);
	for(list*l=list_first(state->operations);l;l=list_next(l)){
		container_val(operation,l,efi_wifi_operation,node);
		__atomic_store_n(&operation->cancelled,true,__ATOMIC_RELEASE);
	}
	mutex_unlock(&state->lock);
	for(;;){
		mutex_lock_uninterruptible(&state->lock);
		bool pending=state->operation_count!=0;
		mutex_unlock(&state->lock);
		if(!pending)break;
		task_yield();
	}
}

void efi_wifi_image_remove(efi_domain*domain,void*data,struct efi_image_record*image){
	(void)domain;
	efi_wifi_state*state=data;
	mutex_lock_uninterruptible(&state->lock);
	for(list*l=list_first(state->operations);l;l=list_next(l)){
		container_val(operation,l,efi_wifi_operation,node);
		bool owned=false;
		if(operation->event){
			spinlock_lock(&domain->event_lock);
			owned=operation->event->image_record==image;
			spinlock_unlock(&domain->event_lock);
		}
		if(owned){
			log_info("wifi: cancelling operation for removed image");
			__atomic_store_n(&operation->cancelled,true,__ATOMIC_RELEASE);
		}
	}
	mutex_unlock(&state->lock);
}

static void destroy_wifi(efi_domain*domain,void*data){
	efi_wifi_state*state=data;
	efi_wifi_quiesce(domain,state);
	efi_wifi_destroy_stations(domain,state);
	if(state->owner)task_put(state->owner);
	free(state);
}

static const efi_provider_ops wifi_provider={
	.type=EFI_PROVIDER_WIFI,
	.create=create_wifi,
	.refresh=refresh_wifi,
	.quiesce=efi_wifi_quiesce,
	.image_remove=efi_wifi_image_remove,
	.foreground=foreground_wifi,
	.destroy=destroy_wifi,
	.argument_count=wifi_argument_count,
	.invoke=invoke_wifi,
	.concurrent_calls=true,
};

REGISTER_EFI_PROVIDER(wifi_provider);
