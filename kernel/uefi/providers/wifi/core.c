/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"wifi-private.h"

static efi_wifi_station*find_station(efi_wifi_state*state,uintn_t interface){
	for(list*l=list_first(state->stations);l;l=list_next(l)){
		container_val(station,l,efi_wifi_station,node);
		if(station->wifi2==interface||station->supplicant==interface||station->adapter==interface||
			station->binding==interface)return station;
		for(list*c=list_first(station->children);c;c=list_next(c)){
			container_val(child,c,efi_wifi_child,node);
			if(child->supplicant==interface)return station;
		}
	}
	return NULL;
}

static unsigned wifi_argument_count(unsigned method){
	static const uint8_t counts[EFI_WIFI_METHOD_COUNT]={2,2,2,5,4,4,4,4,4,3,2,2};
	return method<EFI_WIFI_METHOD_COUNT?counts[method]:0;
}

static efi_status invoke_wifi(efi_domain*domain,void*data,unsigned method,const uint64_t*args){
	efi_wifi_state*state=data;
	if(method>=EFI_WIFI_METHOD_COUNT||!args[0]||args[0]>UINTN_MAX)return EFI_INVALID_PARAMETER;
	if(state->stopping)return EFI_ABORTED;
	efi_wifi_station*station=find_station(state,args[0]);
	if(!station)return EFI_INVALID_PARAMETER;
	if(method==EFI_WIFI_GET_NETWORKS)return efi_wifi_get_networks(domain,state,station,args[1]);
	if(method==EFI_WIFI_CONNECT_NETWORK)return efi_wifi_connect_network(domain,state,station,args[1]);
	if(method==EFI_WIFI_DISCONNECT_NETWORK)return efi_wifi_disconnect_network(domain,state,station,args[1]);
	if(method<=EFI_WIFI_SUPPLICANT_GET)return efi_wifi_supplicant_call(domain,state,station,(efi_wifi_method)method,args);
	if(method<=EFI_WIFI_ADAPTER_TYPES)return efi_wifi_adapter_call(domain,state,station,(efi_wifi_method)method,args);
	if(method==EFI_WIFI_SUPPLICANT_CREATE_CHILD)return efi_wifi_create_child(domain,station,args[1]);
	if(method==EFI_WIFI_SUPPLICANT_DESTROY_CHILD)return efi_wifi_destroy_child(domain,station,args[1]);
	return EFI_UNSUPPORTED;
}

static int create_wifi(efi_domain*domain,void**output){
	efi_wifi_state*state=zalloc(sizeof(*state));
	if(!state)return ENOMEM;
	state->domain=domain;
	mutex_init(&state->lock,"efi-wifi");
	*output=state;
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
	state->stopping=true;
	for(list*l=list_first(state->operations);l;l=list_next(l)){
		container_val(operation,l,efi_wifi_operation,node);
		operation->cancelled=true;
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

static void destroy_wifi(efi_domain*domain,void*data){
	efi_wifi_state*state=data;
	efi_wifi_quiesce(domain,state);
	efi_wifi_destroy_stations(domain,state);
	free(state);
}

static const efi_provider_ops wifi_provider={
	.type=EFI_PROVIDER_WIFI,
	.create=create_wifi,
	.refresh=refresh_wifi,
	.quiesce=efi_wifi_quiesce,
	.destroy=destroy_wifi,
	.argument_count=wifi_argument_count,
	.invoke=invoke_wifi,
	.concurrent_calls=true,
};

REGISTER_EFI_PROVIDER(wifi_provider);
