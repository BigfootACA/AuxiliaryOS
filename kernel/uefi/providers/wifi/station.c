/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"wifi-private.h"
#include<errno.h>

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
	return r?r:status;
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

static int write_protocols(efi_domain*domain,efi_wifi_station*station){
	efi_wifi_state*state=station->state;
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
	uintn_t handle=station->backing;
	const efi_protocol_binding protocols[]={
		{gEfiWiFi2ProtocolGuid,station->wifi2},
		{gEfiSupplicantProtocolGuid,station->supplicant},
		{gEfiAdapterInformationProtocolGuid,station->adapter},
		{gEfiSupplicantServiceBindingProtocolGuid,station->binding},
	};
	status=efi_protocol_install_many(domain,&handle,protocols,ARRAY_SIZE(protocols),false,false,NULL,NULL);
	if(status!=EFI_SUCCESS)return status==EFI_OUT_OF_RESOURCES?ENOMEM:EIO;
	station->handle=handle;
	(void)state;
	return 0;
}

static efi_wifi_station*find_path(efi_wifi_state*state,const char*path){
	for(list*l=list_first(state->stations);l;l=list_next(l)){
		container_val(station,l,efi_wifi_station,node);
		if(!strcmp(station->path,path))return station;
	}
	return NULL;
}

static int start_station(efi_domain*domain,efi_wifi_state*state,const char*path){
	efi_wifi_station*station=zalloc(sizeof(*station));
	if(!station)return ENOMEM;
	station->state=state;
	station->children=NULL;
	strncpy(station->path,path,sizeof(station->path)-1);
	bool claimed=false;
	int r=ipcbus_kconn_create(65536,&station->bus);
	if(r)goto release;
	r=station_call(station->bus,path,"Claim",NULL,NULL,0,NULL);
	if(r)goto release;
	claimed=true;
	r=ipcbus_kconn_subscribe(station->bus,path,"Events",1,&station->events);
	if(r)goto release;
	r=write_protocols(domain,station);
	if(r)goto release;
	mutex_lock_uninterruptible(&state->lock);
	list_obj_add(&state->stations,&station->node);
	mutex_unlock(&state->lock);
	return 0;
release:
	if(claimed)(void)station_call(station->bus,path,"Release",NULL,NULL,0,NULL);
fail:
	if(station->backing)efi_domain_free_owned(domain,station->backing,1);
	if(station->stubs)efi_domain_free_owned(domain,station->stubs,1);
	if(station->events)ipcbus_ksub_destroy(station->events);
	if(station->bus)ipcbus_kconn_destroy(station->bus);
	free(station);
	return r?:EIO;
}

int efi_wifi_discover(efi_domain*domain,efi_wifi_state*state){
	static uint64_t reply[2048];
	ipcbus_writer w;
	ipcbus_kconn*bus=NULL;
	const void*data=NULL;
	size_t length=0,reply_len=0;
	int r=ipcbus_kconn_create(65536,&bus);
	if(r)return r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"prefix");
	ipcbus_write_string(&w,"/kernel/wireless");
	ipcbus_write_map_end(&w);
	if((r=ipcbus_writer_finish(&w,&data,&length)))goto out;
	int status=0;
	if((r=ipcbus_kconn_call(bus,"/bus","List",data,length,reply,sizeof(reply),&reply_len,&status,1000)))goto out;
	if(status<0){r=-status;goto out;}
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
		mutex_lock_uninterruptible(&state->lock);
		bool known=find_path(state,parent)!=NULL;
		mutex_unlock(&state->lock);
		if(known)continue;
		(void)start_station(domain,state,parent);
	}
	r=0;
out:
	ipcbus_writer_fini(&w);
	ipcbus_kconn_destroy(bus);
	return r;
}

void efi_wifi_destroy_stations(efi_domain*domain,efi_wifi_state*state){
	while(state->stations){
		container_val(station,list_first(state->stations),efi_wifi_station,node);
		list_obj_strip(&state->stations,&station->node);
		while(station->children){
			container_val(child,list_first(station->children),efi_wifi_child,node);
			list_obj_strip(&station->children,&child->node);
			efi_protocol_remove_handle(domain,child->handle);
			efi_domain_free_owned(domain,child->backing,1);
			free(child);
		}
		efi_protocol_remove_handle(domain,station->handle);
		(void)station_call(station->bus,station->path,"Release",NULL,NULL,0,NULL);
		if(station->events)ipcbus_ksub_destroy(station->events);
		if(station->bus)ipcbus_kconn_destroy(station->bus);
		if(station->backing)efi_domain_free_owned(domain,station->backing,1);
		if(station->stubs)efi_domain_free_owned(domain,station->stubs,1);
		crypto_memzero(&station->credential,sizeof(station->credential));
		free(station);
	}
	state->stations=NULL;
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
	if(output>UINTN_MAX||!efi_provider_user_range(domain->mm,output,sizeof(uintn_t),VM_READ|VM_WRITE))
		return EFI_INVALID_PARAMETER;
	efi_wifi_child*child=zalloc(sizeof(*child));
	if(!child)return EFI_OUT_OF_RESOURCES;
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
	uintn_t handle=0;
	status=efi_protocol_install_child(
		domain,station->handle,&gEfiSupplicantServiceBindingProtocolGuid,station->handle,
		&handle,&gEfiSupplicantProtocolGuid,child->supplicant,emit_child,&emit
	);
	if(status!=EFI_SUCCESS)goto fail;
	child->handle=handle;
	list_obj_add(&station->children,&child->node);
	return EFI_SUCCESS;
fail:
	if(child->backing)efi_domain_free_owned(domain,child->backing,1);
	free(child);
	return status;
}

efi_status efi_wifi_destroy_child(efi_domain*domain,efi_wifi_station*station,uint64_t handle){
	if(!handle||handle>UINTN_MAX)return EFI_INVALID_PARAMETER;
	for(list*l=list_first(station->children);l;l=list_next(l)){
		container_val(child,l,efi_wifi_child,node);
		if(child->handle!=(uintn_t)handle)continue;
		efi_protocol_binding binding={gEfiSupplicantProtocolGuid,child->supplicant};
		efi_status status=efi_protocol_uninstall_many(domain,child->handle,&binding,1);
		if(status!=EFI_SUCCESS)return status;
		(void)efi_protocol_close(
			domain,station->handle,&gEfiSupplicantServiceBindingProtocolGuid,station->handle,child->handle
		);
		list_obj_strip(&station->children,&child->node);
		efi_domain_free_owned(domain,child->backing,1);
		free(child);
		return EFI_SUCCESS;
	}
	return EFI_NOT_FOUND;
}
