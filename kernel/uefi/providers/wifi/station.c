/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"wifi-private.h"
#include"../discovery.h"
#include<errno.h>
#include<efi/efi_string.h>
#include<kernel/core/log.h>
#include<kernel/net/event.h>

/* Bumped when a netdev comes or goes, or a held station is released:
 * every Runtime's discovery gets a fresh retry budget. */
#define EFI_WIFI_DISCOVERY_REPLY_WORDS 4096U
static uint64_t wifi_netdev_generation;

#if defined(CONFIG_SELFTEST)&&CONFIG_SELFTEST
static unsigned discovery_failures,station_claims;

unsigned efi_wifi_test_discovery_failures(void){
	return __atomic_load_n(&discovery_failures,__ATOMIC_ACQUIRE);
}

unsigned efi_wifi_test_claims(void){
	return __atomic_load_n(&station_claims,__ATOMIC_ACQUIRE);
}
#endif

static void wifi_netdev_event(const netdev_event*event){
	if(event->type==NETDEV_EVENT_ADD||event->type==NETDEV_EVENT_REMOVE){
		__atomic_add_fetch(&wifi_netdev_generation,1,__ATOMIC_RELEASE);
		efi_provider_discovery_changed();
	}
}

static netdev_event_observer wifi_netdev_observer={
	.name="efi-wifi",
	.event=wifi_netdev_event,
};
REGISTER_NETDEV_EVENT_OBSERVER(efi_wifi,wifi_netdev_observer);

static int station_call(ipcbus_kconn*bus,const char*path,const char*method,ipcbus_writer*w,uint64_t*reply,size_t cap,size_t*len){
	const void*data=NULL;
	uint64_t local[16];
	size_t size=0,actual=0;
	int status=0;
	if(!reply||!cap){
		reply=local;
		cap=ARRAY_SIZE(local);
	}
	if(w&&ipcbus_writer_finish(w,&data,&size))return EINVAL;
	int r=ipcbus_kconn_call(bus,path,method,data,size,reply,cap,&actual,&status,1000);
	if(len)*len=actual;
	return r?r:status<0?-status:status;
}

static bool parse_station_path(const char*path,char*out,size_t size){
	static const char prefix[]="/kernel/wireless/";
	size_t length=strlen(path),base=sizeof(prefix)-1;
	if(length<=base||memcmp(path,prefix,base))return false;
	if(memchr(path+base,'/',length-base))return false;
	if(length>=size)return false;
	memcpy(out,path,length);out[length]=0;
	return true;
}

static int prepare_protocols(efi_domain*domain,efi_wifi_station*station){
	if(efi_provider_stubs_create(domain,EFI_PROVIDER_WIFI,EFI_WIFI_METHOD_COUNT,&station->stubs)!=EFI_SUCCESS)return ENOMEM;
	efi_status status=efi_domain_allocate_owned(domain,efi_bs_data,1,VM_READ|VM_WRITE,&station->backing);
	if(status!=EFI_SUCCESS)return status==EFI_OUT_OF_RESOURCES?ENOMEM:EIO;
	station->wifi2=station->backing;
	station->supplicant=station->backing+64;
	station->adapter=station->backing+128;
	station->binding=station->backing+192;
	const efi_wireless_mac_connection_ii_protocol wifi={
		.get_networks=(efi_wireless_mac_connection_ii_get_networks)(station->stubs+EFI_WIFI_GET_NETWORKS*EFI_PROVIDER_STUB_SIZE),
		.connect_network=(efi_wireless_mac_connection_ii_connect_network)(station->stubs+EFI_WIFI_CONNECT_NETWORK*EFI_PROVIDER_STUB_SIZE),
		.disconnect_network=(efi_wireless_mac_connection_ii_disconnect_network)(station->stubs+EFI_WIFI_DISCONNECT_NETWORK*EFI_PROVIDER_STUB_SIZE),
	};
	const efi_supplicant_protocol supplicant={
		.build_response_packet=(efi_supplicant_build_response_packet)(station->stubs+EFI_WIFI_SUPPLICANT_BUILD*EFI_PROVIDER_STUB_SIZE),
		.process_packet=(efi_supplicant_process_packet)(station->stubs+EFI_WIFI_SUPPLICANT_PROCESS*EFI_PROVIDER_STUB_SIZE),
		.set_data=(efi_supplicant_set_data)(station->stubs+EFI_WIFI_SUPPLICANT_SET*EFI_PROVIDER_STUB_SIZE),
		.get_data=(efi_supplicant_get_data)(station->stubs+EFI_WIFI_SUPPLICANT_GET*EFI_PROVIDER_STUB_SIZE),
	};
	const efi_adapter_information_protocol adapter={
		.get_information=(efi_adapter_info_get_info)(station->stubs+EFI_WIFI_ADAPTER_GET*EFI_PROVIDER_STUB_SIZE),
		.set_information=(efi_adapter_info_set_info)(station->stubs+EFI_WIFI_ADAPTER_SET*EFI_PROVIDER_STUB_SIZE),
		.get_supported_types=(efi_adapter_info_get_supported_types)(station->stubs+EFI_WIFI_ADAPTER_TYPES*EFI_PROVIDER_STUB_SIZE),
	};
	const efi_service_binding_protocol binding={
		.create_child=(efi_service_create_child)(station->stubs+EFI_WIFI_SUPPLICANT_CREATE_CHILD*EFI_PROVIDER_STUB_SIZE),
		.destroy_child=(efi_service_destroy_child)(station->stubs+EFI_WIFI_SUPPLICANT_DESTROY_CHILD*EFI_PROVIDER_STUB_SIZE),
	};
	memcpy((void*)mm_phys_to_virt(station->wifi2),&wifi,sizeof(wifi));
	memcpy((void*)mm_phys_to_virt(station->supplicant),&supplicant,sizeof(supplicant));
	memcpy((void*)mm_phys_to_virt(station->adapter),&adapter,sizeof(adapter));
	memcpy((void*)mm_phys_to_virt(station->binding),&binding,sizeof(binding));
	return 0;
}

static int publish_protocols(efi_domain*domain,efi_wifi_station*station){
	uintn_t handle=station->backing;
	efi_status status;
	const efi_protocol_binding protocols[]={
		{gEfiWiFi2ProtocolGuid,station->wifi2},
		{gEfiSupplicantProtocolGuid,station->supplicant},
		{gEfiAdapterInformationProtocolGuid,station->adapter},
		{gEfiSupplicantServiceBindingProtocolGuid,station->binding},
	};
	status=efi_protocol_install_many(domain,&handle,protocols,ARRAY_SIZE(protocols),false,false,NULL,NULL);
	if(status!=EFI_SUCCESS)return status==EFI_OUT_OF_RESOURCES?ENOMEM:EIO;
	station->handle=handle;
	return 0;
}

static efi_wifi_station*find_path(efi_wifi_state*state,const char*path){
	for(list*l=list_first(state->stations);l;l=list_next(l)){
		container_val(station,l,efi_wifi_station,node);
		if(!station->removed&&!strcmp(station->path,path))return station;
	}
	return NULL;
}

void efi_wifi_credential_clear(efi_wifi_station*station){
	if(station)crypto_memzero(&station->credential,sizeof(station->credential));
}

static void remember_wifi_guard(efi_wifi_station*station,uintn_t backing){
	if(!station||!backing)return;
	efi_wifi_state*state=station->state;
	mutex_lock_uninterruptible(&state->lock);
	for(size_t i=0;i<station->teardown_guard_count;i++)
		if(station->teardown_guards[i]==backing)goto done;
	if(station->teardown_guard_count<station->teardown_guard_limit)
		station->teardown_guards[station->teardown_guard_count++]=backing;
	else station->teardown_guard_overflow=true;
done:
	mutex_unlock(&state->lock);
}

#if defined(CONFIG_SELFTEST)&&CONFIG_SELFTEST
static int(*test_claimed)(efi_domain*domain);

void efi_wifi_test_claimed_hook(int(*claimed)(efi_domain*domain)){
	__atomic_store_n(&test_claimed,claimed,__ATOMIC_RELEASE);
}
#endif

/*
 * Every claim a Runtime gives up goes through here. The other Runtimes are
 * kicked; this one is not. Releasing a station that was held renews every
 * retry budget. A release from a failed start does not: a peer that keeps
 * failing too stops at its own budget, so two failing Runtimes cannot
 * ping-pong.
 */
static void release_claim(efi_domain*domain,efi_wifi_station*station,bool held){
	(void)station_call(station->bus,station->path,"Release",NULL,NULL,0,NULL);
	if(held)__atomic_add_fetch(&wifi_netdev_generation,1,__ATOMIC_RELEASE);
	efi_provider_discovery_changed_except(domain);
}

static void destroy_station(efi_domain*domain,efi_wifi_station*station){
	bool stub_teardown_blocked=false;
	while(station->children){
		container_val(child,list_first(station->children),efi_wifi_child,node);
		efi_protocol_binding binding={gEfiSupplicantProtocolGuid,child->supplicant};

		list_obj_strip(&station->children,&child->node);
		efi_status child_status=efi_protocol_remove_binding_guarded(
			domain,child->handle,&binding,child->backing,1
		);
		if(child_status!=EFI_SUCCESS){
			remember_wifi_guard(station,child->backing);
			log_warn("wifi: retaining child protocol during station teardown: %s",
				efi_status_to_string(child_status));
		}
		(void)efi_protocol_close(domain,station->handle,
				&gEfiSupplicantServiceBindingProtocolGuid,
				station->handle,child->handle);
		uintn_t child_backing=child->backing;
		efi_status child_free=efi_wifi_child_put(domain,station->state,child);
		if(child_free!=EFI_SUCCESS&&child_free!=EFI_NOT_FOUND)
			remember_wifi_guard(station,child_backing);
	}
	efi_status handle_status=station->handle?
		efi_protocol_remove_handle(domain,station->handle):EFI_SUCCESS;
	if(handle_status!=EFI_SUCCESS){
		stub_teardown_blocked=true;
		remember_wifi_guard(station,station->backing);
		log_warn("wifi: retaining station handle after teardown: %s",
			efi_status_to_string(handle_status));
	}
	if(handle_status==EFI_ACCESS_DENIED)
		efi_protocol_queue_remove_handle(domain,station->handle);
	if(station->bus)release_claim(domain,station,true);
	if(station->events)ipcbus_ksub_destroy(station->events);
	if(station->bus)ipcbus_kconn_destroy(station->bus);
	cfg80211_scan_tracker_put(station->scan_tracker);
	efi_status backing_free=station->backing?
		efi_protocol_free_owned_guarded(domain,station->backing,1):EFI_SUCCESS;
	if(station->backing&&backing_free!=EFI_SUCCESS&&backing_free!=EFI_NOT_FOUND)
		remember_wifi_guard(station,station->backing);
	if(station->stubs){
		if(station->teardown_guard_overflow)stub_teardown_blocked=true;
		if(stub_teardown_blocked||station->teardown_guard_count||backing_free!=EFI_SUCCESS)
			(void)efi_protocol_defer_owned_free_many(
				domain,station->stubs,1,station->teardown_guards,
				station->teardown_guard_count
			);
		else (void)efi_protocol_free_owned_guarded(domain,station->stubs,1);
	}
	free(station->teardown_guards);
	efi_wifi_credential_clear(station);
	crypto_memzero(station,sizeof(*station));
	free(station);
}

void efi_wifi_station_put(efi_wifi_station*station){
	if(!station)return;
	efi_wifi_state*state=station->state;
	mutex_lock_uninterruptible(&state->lock);
	bool destroy=--station->refs==0;
	mutex_unlock(&state->lock);
	if(destroy)destroy_station(state->domain,station);
}

efi_status efi_wifi_child_put(efi_domain*domain,efi_wifi_state*state,efi_wifi_child*child){
	if(!child)return EFI_INVALID_PARAMETER;
	mutex_lock_uninterruptible(&state->lock);
	bool destroy=--child->refs==0;
	mutex_unlock(&state->lock);
	if(!destroy)return EFI_SUCCESS;
	efi_status backing_status=efi_protocol_free_owned_guarded(domain,child->backing,1);
	if(backing_status!=EFI_SUCCESS&&backing_status!=EFI_NOT_FOUND)
		remember_wifi_guard(child->station,child->backing);
	{
		crypto_memzero(child,sizeof(*child));
		free(child);
	}
	return backing_status;
}

static void cancel_station_locked(efi_wifi_state*state,efi_wifi_station*station){
	__atomic_store_n(&station->removed,true,__ATOMIC_RELEASE);
	for(list*l=list_first(state->operations);l;l=list_next(l)){
		container_val(operation,l,efi_wifi_operation,node);
		if(operation->station==station){
			log_info("wifi: cancelling operation for removed station %s",station->path);
			__atomic_store_n(&operation->cancelled,true,__ATOMIC_RELEASE);
		}
	}
}

void efi_wifi_cancel_station(efi_wifi_state*state,efi_wifi_station*station){
	if(!state||!station)return;
	mutex_lock_uninterruptible(&state->lock);
	cancel_station_locked(state,station);
	mutex_unlock(&state->lock);
}

static int start_station(efi_domain*domain,efi_wifi_state*state,const char*path,uint64_t generation,bool*foreign){
	efi_wifi_station*station=zalloc(sizeof(*station));
	if(!station)return ENOMEM;
	station->teardown_guards=calloc(EFI_PROTOCOL_LIMIT,sizeof(*station->teardown_guards));
	if(!station->teardown_guards){
		free(station);
		return ENOMEM;
	}
	station->teardown_guard_limit=EFI_PROTOCOL_LIMIT;
	station->state=state;
	station->refs=1;
	station->seen_generation=generation;
	station->children=NULL;
	strncpy(station->path,path,sizeof(station->path)-1);
	bool claimed=false;
	int r=ipcbus_kconn_create(65536,&station->bus);
	if(r)goto release;
#if defined(CONFIG_SELFTEST)&&CONFIG_SELFTEST
	__atomic_add_fetch(&station_claims,1,__ATOMIC_RELEASE);
#endif
	r=station_call(station->bus,path,"Claim",NULL,NULL,0,NULL);
	/* Another bus, such as another Runtime's station, owns it: not ours. */
	if(r==EBUSY)*foreign=true;
	if(r)goto release;
	claimed=true;
#if defined(CONFIG_SELFTEST)&&CONFIG_SELFTEST
	int(*hook)(efi_domain*)=__atomic_load_n(&test_claimed,__ATOMIC_ACQUIRE);
	if(hook&&(r=hook(domain)))goto release;
#endif
	r=cfg80211_scan_tracker_get(path,station->bus,&station->scan_tracker);
	if(r)goto release;
	r=ipcbus_kconn_subscribe(station->bus,path,"Events",1,&station->events);
	if(r)goto release;
	r=prepare_protocols(domain,station);
	if(r)goto release;
	mutex_lock_uninterruptible(&state->lock);
	if(state->stopping||find_path(state,path)){
		mutex_unlock(&state->lock);
		r=ECANCELED;
		goto release;
	}
	r=publish_protocols(domain,station);
	if(r){
		mutex_unlock(&state->lock);
		goto release;
	}
	list_obj_add(&state->stations,&station->node);
	mutex_unlock(&state->lock);
	return 0;
release:
	if(claimed)release_claim(domain,station,false);
fail:
	if(station->handle)(void)efi_protocol_remove_handle(domain,station->handle);
	if(station->backing)(void)efi_protocol_free_owned_guarded(
		domain,station->backing,1
	);
	if(station->stubs)(void)efi_protocol_free_owned_guarded(
		domain,station->stubs,1
	);
	if(station->events)ipcbus_ksub_destroy(station->events);
	if(station->bus)ipcbus_kconn_destroy(station->bus);
	cfg80211_scan_tracker_put(station->scan_tracker);
	free(station->teardown_guards);
	efi_wifi_credential_clear(station);
	crypto_memzero(station,sizeof(*station));
	free(station);
	return r?:EIO;
}

int efi_wifi_discover(efi_domain*domain,efi_wifi_state*state){
	uint64_t*reply;
	uint64_t netdev_generation,latest_netdev_generation;
	ipcbus_writer w;
	ipcbus_kconn*bus=NULL;
	const void*data=NULL;
	size_t length=0,reply_len=0;
	bool found=false,station_failed=false,retry_discovery=false,skipped=false;
	int r;
	mutex_lock_uninterruptible(&state->lock);
	bool stopping=state->stopping;
	mutex_unlock(&state->lock);
	if(stopping)return ECANCELED;
	r=ipcbus_kconn_create(65536,&bus);
	if(r)return r;
	reply=zalloc(EFI_WIFI_DISCOVERY_REPLY_WORDS*sizeof(*reply));
	if(!reply){
		ipcbus_kconn_destroy(bus);
		return ENOMEM;
	}
	mutex_lock_uninterruptible(&state->discovery_lock);
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"prefix");
	ipcbus_write_string(&w,"/kernel/wireless");
	ipcbus_write_map_end(&w);
	if((r=ipcbus_writer_finish(&w,&data,&length)))goto out;
	int status=0;
	if((r=ipcbus_kconn_call(bus,"/bus","List",data,length,reply,
		EFI_WIFI_DISCOVERY_REPLY_WORDS*sizeof(*reply),&reply_len,&status,1000)))goto out;
	if(status<0){r=-status;goto out;}
	netdev_generation=__atomic_load_n(&wifi_netdev_generation,__ATOMIC_ACQUIRE);
	mutex_lock_uninterruptible(&state->lock);
	if(state->stopping){
		mutex_unlock(&state->lock);
		r=ECANCELED;
		goto out;
	}
	if(state->netdev_generation!=netdev_generation){
		state->netdev_generation=netdev_generation;
		state->discovery_retries=0;
	}
	/* Out of retries for this generation: list, but claim nothing. */
	bool spent=state->discovery_retries>=EFI_WIFI_DISCOVERY_RETRIES;
	uint64_t generation=++state->discovery_generation;
	if(!generation){
		generation=state->discovery_generation=1;
		for(list*l=list_first(state->stations);l;l=list_next(l)){
			container_val(station,l,efi_wifi_station,node);
			station->seen_generation=0;
			station->missing_generation=0;
			station->missing_count=0;
		}
	}
	mutex_unlock(&state->lock);
	ipcbus_view root=ipcbus_view_root(reply,reply_len,NULL);
	for(size_t i=0;i<ipcbus_view_count(root);i++){
		ipcbus_view row=ipcbus_view_at(root,i);
		const char*name=ipcbus_view_string(ipcbus_view_get(row,"name"),NULL);
		const char*path=ipcbus_view_string(ipcbus_view_get(row,"path"),NULL);
		int64_t kind=0;
		if(!name||!path||strcmp(name,"State"))continue;
		if(!ipcbus_view_int(ipcbus_view_get(row,"kind"),&kind)||kind!=IPCBUS_OBJ_PROPERTY)continue;
		char parent[64];
		if(!parse_station_path(path,parent,sizeof(parent)))continue;
		found=true;
		mutex_lock_uninterruptible(&state->lock);
		efi_wifi_station*existing=find_path(state,parent);
		if(existing){
			existing->seen_generation=generation;
			existing->missing_count=0;
		}
		mutex_unlock(&state->lock);
		if(existing)continue;
		if(spent){
			skipped=true;
			continue;
		}
		bool foreign=false;
		int start=start_station(domain,state,parent,generation,&foreign);
		/* No retry for an owned device: its release triggers discovery. */
		if(foreign)log_debug("wifi: Runtime %llu leaves %s to its owner",(unsigned long long)domain->id,parent);
		else if(start&&start!=ECANCELED){
			log_warn("wifi: Runtime %llu station discovery %s failed: %s",
				(unsigned long long)domain->id,parent,strerror(start));
			station_failed=true;
#if defined(CONFIG_SELFTEST)&&CONFIG_SELFTEST
			__atomic_add_fetch(&discovery_failures,1,__ATOMIC_RELEASE);
#endif
		}
	}
	for(;;){
		mutex_lock_uninterruptible(&state->lock);
		efi_wifi_station*removed=NULL;
		bool retry=false;
		for(list*l=list_first(state->stations);l;l=list_next(l)){
			container_val(station,l,efi_wifi_station,node);
			if(station->seen_generation==generation){
				station->missing_generation=0;
				station->missing_count=0;
				continue;
			}
			if(station->missing_generation==generation)continue;
			station->missing_generation=generation;
			if(!station->missing_count++){
				retry=true;
				continue;
			}
			removed=station;
			cancel_station_locked(state,station);
			list_obj_strip(&state->stations,&station->node);
			break;
		}
		mutex_unlock(&state->lock);
		if(retry)efi_provider_discovery_schedule(domain);
		if(!removed)break;
		efi_wifi_station_put(removed);
	}
	latest_netdev_generation=__atomic_load_n(&wifi_netdev_generation,__ATOMIC_ACQUIRE);
	mutex_lock_uninterruptible(&state->lock);
	if(state->netdev_generation!=latest_netdev_generation){
		state->netdev_generation=latest_netdev_generation;
		state->discovery_retries=0;
	}
	if(!state->stopping&&(station_failed||(!found&&!state->stations))&&
		state->discovery_retries<EFI_WIFI_DISCOVERY_RETRIES){
		state->discovery_retries++;
		retry_discovery=true;
	}else if(!state->stopping&&found&&!station_failed&&!skipped)state->discovery_retries=0;
	mutex_unlock(&state->lock);
	r=retry_discovery?EAGAIN:0;
out:
	ipcbus_writer_fini(&w);
	ipcbus_kconn_destroy(bus);
	free(reply);
	mutex_unlock(&state->discovery_lock);
	return r;
}

void efi_wifi_destroy_stations(efi_domain*domain,efi_wifi_state*state){
	(void)domain;
	for(;;){
		mutex_lock_uninterruptible(&state->lock);
		efi_wifi_station*station=state->stations?
			container_of(list_first(state->stations),efi_wifi_station,node):NULL;
		if(station){
			cancel_station_locked(state,station);
			list_obj_strip(&state->stations,&station->node);
		}
		mutex_unlock(&state->lock);
		if(!station)break;
		efi_wifi_station_put(station);
	}
	mutex_lock_uninterruptible(&state->lock);
	state->stations=NULL;
	mutex_unlock(&state->lock);
}

static efi_status read_state(efi_domain*domain,efi_wifi_station*station,ipcbus_view*state_view,uint8_t*storage,size_t size){
	(void)domain;
	size_t length=0;
	int r=ipcbus_kproperty_get(station->path,"State",storage,size,&length,NULL);
	if(r)return r==ENOENT?EFI_NOT_FOUND:EFI_DEVICE_ERROR;
	*state_view=ipcbus_view_root(storage,length,NULL);
	return ipcbus_view_type(*state_view)==IPCBUS_TYPE_MAP?EFI_SUCCESS:EFI_DEVICE_ERROR;
}

efi_status efi_wifi_link_state(efi_domain*domain,efi_wifi_station*station,efi_80211_link_state*link){
	uint8_t storage[2048];
	ipcbus_view view;
	efi_status status=read_state(domain,station,&view,storage,sizeof(storage));
	if(status!=EFI_SUCCESS)return status;
	const char*phase=ipcbus_view_string(ipcbus_view_get(view,"state"),NULL);
	bool authorized=false;
	(void)ipcbus_view_bool(ipcbus_view_get(view,"authorized"),&authorized);
	if(authorized&&phase&&!strcmp(phase,"associated"))*link=ieee80211_authenticated_associated;
	else if(phase&&!strcmp(phase,"authenticated"))*link=ieee80211_authenticated_unassociated;
	else if(phase&&(!strcmp(phase,"authenticating")||!strcmp(phase,"associating")))*link=ieee80211_pending_rsn_authentication;
	else *link=ieee80211_unauthenticated_unassociated;
	return EFI_SUCCESS;
}

efi_status efi_wifi_media_state(efi_domain*domain,efi_wifi_station*station,efi_status*media){
	uint8_t storage[2048];
	ipcbus_view view;
	efi_status status=read_state(domain,station,&view,storage,sizeof(storage));
	if(status!=EFI_SUCCESS){
		*media=EFI_NO_MEDIA;
		return status;
	}
	bool authorized=false;
	(void)ipcbus_view_bool(ipcbus_view_get(view,"authorized"),&authorized);
	*media=authorized?EFI_SUCCESS:EFI_NO_MEDIA;
	return EFI_SUCCESS;
}

efi_status efi_wifi_media_type(efi_domain*domain,efi_wifi_station*station,uint8_t*type){
	(void)domain;(void)station;
	*type=EFI_WIFI_MEDIA_TYPE_WIRELESS;
	return EFI_SUCCESS;
}

typedef struct child_output{
	efi_domain*domain;
	uintn_t address;
}child_output;

static efi_status emit_child(uintn_t handle,void*context){
	child_output*output=context;
	return mm_copy_to_user(output->domain->mm,output->address,&handle,sizeof(handle))?EFI_INVALID_PARAMETER:EFI_SUCCESS;
}

efi_status efi_wifi_create_child(efi_domain*domain,efi_wifi_station*station,uint64_t output){
	uintn_t handle = 0;

	if(output>UINTN_MAX||!efi_provider_user_range(domain->mm,output,sizeof(uintn_t),VM_READ|VM_WRITE))
		return EFI_INVALID_PARAMETER;
	if (mm_copy_from_user(domain->mm, &handle, output, sizeof(handle)))
		return EFI_INVALID_PARAMETER;
	efi_wifi_child*child=zalloc(sizeof(*child));
	if(!child)return EFI_OUT_OF_RESOURCES;
	child->refs=1;
	efi_status status=efi_domain_allocate_owned(domain,efi_bs_data,1,VM_READ|VM_WRITE,&child->backing);
	if(status!=EFI_SUCCESS)goto fail;
	child->supplicant=child->backing;
	const efi_supplicant_protocol supplicant={
		.build_response_packet=(efi_supplicant_build_response_packet)(station->stubs+EFI_WIFI_SUPPLICANT_BUILD*EFI_PROVIDER_STUB_SIZE),
		.process_packet=(efi_supplicant_process_packet)(station->stubs+EFI_WIFI_SUPPLICANT_PROCESS*EFI_PROVIDER_STUB_SIZE),
		.set_data=(efi_supplicant_set_data)(station->stubs+EFI_WIFI_SUPPLICANT_SET*EFI_PROVIDER_STUB_SIZE),
		.get_data=(efi_supplicant_get_data)(station->stubs+EFI_WIFI_SUPPLICANT_GET*EFI_PROVIDER_STUB_SIZE),
	};
	memcpy((void*)mm_phys_to_virt(child->supplicant),&supplicant,sizeof(supplicant));
	child_output emit={domain,output};
	efi_wifi_state*state=station->state;
	mutex_lock_uninterruptible(&state->lock);
	if(state->stopping||station->removed){
		status=state->stopping?EFI_ABORTED:EFI_NOT_FOUND;
		mutex_unlock(&state->lock);
		goto fail;
	}
	status=efi_protocol_install_child(
		domain,station->handle,&gEfiSupplicantServiceBindingProtocolGuid,station->handle,
		&handle,&gEfiSupplicantProtocolGuid,child->supplicant,emit_child,&emit
	);
	if(status==EFI_SUCCESS){
			child->station=station;
		child->handle=handle;
		list_obj_add(&station->children,&child->node);
	}
	mutex_unlock(&state->lock);
	if(status==EFI_SUCCESS)return EFI_SUCCESS;
fail:
	if(child->backing)efi_protocol_free_owned_guarded(domain,child->backing,1);
	free(child);
	return status;
}

efi_status efi_wifi_destroy_child(efi_domain*domain,efi_wifi_station*station,uint64_t handle){
	if(!domain||!station||!handle||handle>UINTN_MAX)return EFI_INVALID_PARAMETER;
	if(!efi_protocol_handle_valid(domain,(uintn_t)handle))return EFI_INVALID_PARAMETER;
	efi_wifi_state*state=station->state;
	mutex_lock_uninterruptible(&state->lock);
	for(list*l=list_first(station->children);l;l=list_next(l)){
		container_val(child,l,efi_wifi_child,node);
		if(child->handle!=(uintn_t)handle)continue;
		efi_protocol_binding binding={gEfiSupplicantProtocolGuid,child->supplicant};
		efi_status status=efi_protocol_uninstall_many_guarded(
			domain,child->handle,&binding,1,child->backing,1
		);
		if(status!=EFI_SUCCESS){
			mutex_unlock(&state->lock);
			return status;
		}
		(void)efi_protocol_close(
			domain,station->handle,&gEfiSupplicantServiceBindingProtocolGuid,station->handle,child->handle
		);
		list_obj_strip(&station->children,&child->node);
		mutex_unlock(&state->lock);
		efi_wifi_child_put(domain,state,child);
		return EFI_SUCCESS;
	}
	mutex_unlock(&state->lock);
	return EFI_UNSUPPORTED;
}
