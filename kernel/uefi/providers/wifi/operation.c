/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"wifi-private.h"
#include<kernel/time/timer.h>
#include<kernel/core/log.h>
#include<stdio.h>

struct scan_net{
	uint8_t ssid[32];
	uint8_t ssid_len;
	uint8_t bssid[6];
	int64_t frequency;
	int64_t signal;
	uint16_t capability;
	uint8_t akm[8];
	uint8_t akm_count;
	uint8_t cipher[4];
	uint8_t cipher_count;
};

typedef struct operation_result{
	efi_status status;
	efi_80211_connect_network_result_code result;
}operation_result;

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
	int r=ipcbus_kconn_call(bus,path,method,data,size,reply,cap,&actual,&status,2000);
	if(len)*len=actual;
	return r?r:status;
}

static bool event_wait(
	efi_wifi_operation*operation,const char*type,const char*second,unsigned timeout_ms,
	int*event_status,bool*was_second
){
	uint64_t deadline=timer_read_milliseconds()+timeout_ms;
	*was_second=false;
	for(;;){
		if(operation->cancelled||operation->station->state->stopping)return false;
		uint64_t now=timer_read_milliseconds();
		if(now>=deadline)return false;
		struct ipcbus_recv_ent ents[8];
		size_t count=0;
		unsigned wait=deadline-now>EFI_WIFI_POLL_MS?EFI_WIFI_POLL_MS:(unsigned)(deadline-now);
		int r=ipcbus_kconn_recv(operation->station->bus,NULL,0,ents,ARRAY_SIZE(ents),wait,&count);
		if(r)continue;
		uint32_t release[8];
		size_t nrelease=0;
		bool matched=false;
		for(size_t i=0;i<count;i++){
			ipcbus_view value=ipcbus_kconn_value(operation->station->bus,&ents[i]);
			const char*name=ipcbus_view_string(ipcbus_view_get(value,"type"),NULL);
			int64_t status=0;
			if(name&&(!strcmp(name,type)||(second&&!strcmp(name,second)))){
				(void)ipcbus_view_int(ipcbus_view_get(value,"status"),&status);
				*event_status=(int)status;
				matched=true;
				*was_second=second&&!strcmp(name,second);
			}
			release[nrelease++]=ents[i].handle;
		}
		if(nrelease){
			size_t dropped=0;
			(void)ipcbus_kconn_recv(operation->station->bus,release,nrelease,NULL,0,0,&dropped);
		}
		if(matched)return true;
	}
}

static const uint8_t*find_ie(const uint8_t*ies,size_t length,uint8_t id,size_t*size){
	for(size_t offset=0;offset+2<=length;offset+=ies[offset+1]+2){
		if(ies[offset+1]>length-offset-2)break;
		if(ies[offset]==id){
			*size=ies[offset+1];
			return ies+offset+2;
		}
	}
	return NULL;
}

static bool parse_rsn(const uint8_t*rsn,size_t length,struct scan_net*net){
	if(length<8||rsn[0]||rsn[1])return false;
	const uint8_t*end=rsn+length;
	const uint8_t*p=rsn+2;
	if(p+4>end)return false;
	p+=4;
	if(p+2>end)return false;
	unsigned count=(unsigned)p[0]|((unsigned)p[1]<<8);
	p+=2;
	if(!count||count>(size_t)(end-p)/4)return false;
	for(unsigned i=0;i<count&&net->cipher_count<ARRAY_SIZE(net->cipher);i++,p+=4)
		if(p[0]==0&&p[1]==0x0f&&p[2]==0xac)net->cipher[net->cipher_count++]=p[3];
	if(p+2>end)return false;
	count=(unsigned)p[0]|((unsigned)p[1]<<8);
	p+=2;
	if(!count||count>(size_t)(end-p)/4)return false;
	for(unsigned i=0;i<count&&net->akm_count<ARRAY_SIZE(net->akm);i++,p+=4){
		if(p[0]||p[1]!=0x0f||p[2]!=0xac)continue;
		if(p[3]==2||p[3]==4||p[3]==6||p[3]==8||p[3]==9)net->akm[net->akm_count++]=p[3];
	}
	return net->akm_count!=0&&net->cipher_count!=0;
}

static bool scan_network(ipcbus_view bss,struct scan_net*net){
	size_t length=0;
	memzero(net,sizeof(*net));
	const uint8_t*ssid=ipcbus_view_blob(ipcbus_view_get(bss,"ssid"),&length);
	if(!ssid)return false;
	if(length>sizeof(net->ssid))return false;
	memcpy(net->ssid,ssid,net->ssid_len=length);
	const uint8_t*bssid=ipcbus_view_blob(ipcbus_view_get(bss,"bssid"),&length);
	if(bssid&&length==6)memcpy(net->bssid,bssid,6);
	int64_t capability=0;
	(void)ipcbus_view_int(ipcbus_view_get(bss,"frequency"),&net->frequency);
	(void)ipcbus_view_int(ipcbus_view_get(bss,"signal_mbm"),&net->signal);
	if(ipcbus_view_int(ipcbus_view_get(bss,"capability"),&capability))net->capability=(uint16_t)capability;
	const uint8_t*ies=ipcbus_view_blob(ipcbus_view_get(bss,"ies"),&length);
	size_t rsn_length=0;
	const uint8_t*rsn=ies?find_ie(ies,length,48,&rsn_length):NULL;
	return !rsn||parse_rsn(rsn,rsn_length,net);
}

static size_t network_bytes(const struct scan_net*net){
	size_t size=0;
	if(net->akm_count)size+=offsetof(efi_80211_akm_suite_selector,akm_suite_list)+net->akm_count*sizeof(efi_80211_suite_selector);
	if(net->cipher_count)size+=offsetof(efi_80211_cipher_suite_selector,cipher_suite_list)+net->cipher_count*sizeof(efi_80211_suite_selector);
	return size;
}

static efi_status build_networks(efi_domain*domain,efi_wifi_station*station,efi_80211_get_networks_result**result){
	static uint64_t reply[128];
	ipcbus_khandle handles[1]={{0}};
	size_t handle_count=0,reply_len=0;
	int status=0;
	int r=ipcbus_kconn_call_handles(
		station->bus,station->path,"ScanResults",NULL,0,NULL,0,reply,sizeof(reply),&reply_len,&status,2000,
		handles,ARRAY_SIZE(handles),&handle_count
	);
	shmem_kmapping*mapping=NULL;
	void*address=NULL;
	efi_status outcome=EFI_DEVICE_ERROR;
	if(r||status<0||handle_count!=1||
		shmem_kmap(handles[0].file,handles[0].offset,handles[0].size,false,&mapping,&address))goto out;
	ipcbus_view list=ipcbus_view_root(address,handles[0].size,NULL);
	struct scan_net networks[EFI_WIFI_NETWORK_LIMIT];
	unsigned count=0;
	for(size_t i=0;i<ipcbus_view_count(list)&&count<EFI_WIFI_NETWORK_LIMIT;i++){
		struct scan_net net;
		if(!scan_network(ipcbus_view_at(list,i),&net)||!net.ssid_len)continue;
		bool duplicate=false;
		for(unsigned j=0;j<count;j++)
			if(networks[j].ssid_len==net.ssid_len&&!memcmp(networks[j].ssid,net.ssid,net.ssid_len))duplicate=true;
		if(!duplicate)networks[count++]=net;
	}
	if(!count){
		outcome=EFI_NOT_FOUND;
		goto out;
	}
	size_t total=offsetof(efi_80211_get_networks_result,network_desc)+count*sizeof(efi_80211_network_description);
	for(unsigned i=0;i<count;i++)total+=network_bytes(&networks[i]);
	uintn_t guest=0;
	if(efi_domain_allocate_pool(domain,efi_bs_data,total,&guest)!=EFI_SUCCESS){
		outcome=EFI_OUT_OF_RESOURCES;
		goto out;
	}
	efi_80211_get_networks_result*out=(void*)mm_phys_to_virt(guest);
	uint8_t*tail=(uint8_t*)out+offsetof(efi_80211_get_networks_result,network_desc)+
		count*sizeof(efi_80211_network_description);
	uintn_t tail_guest=guest+((uintptr_t)tail-(uintptr_t)out);
	out->num_of_network_desc=count;
	for(unsigned i=0;i<count;i++){
		efi_80211_network_description*description=&out->network_desc[i];
		struct scan_net*net=&networks[i];
		description->network.bss_type=ieee_infrastructure_bss;
		description->network.ssid.ssid_len=net->ssid_len;
		memcpy(description->network.ssid.ssid,net->ssid,net->ssid_len);
		int64_t dbm=net->signal/100;
		if(dbm<-100)dbm=-100;
		if(dbm>-40)dbm=-40;
		description->network_quality=(uint8_t)((dbm+100)*100/60);
		if(net->akm_count){
			efi_80211_akm_suite_selector*akm=(void*)tail;
			description->network.akm_suite=(void*)tail_guest;
			akm->akm_suite_count=net->akm_count;
			for(unsigned j=0;j<net->akm_count;j++){
				akm->akm_suite_list[j]=(efi_80211_suite_selector){{0x00,0x0f,0xac},net->akm[j]};
			}
			size_t used=offsetof(efi_80211_akm_suite_selector,akm_suite_list)+net->akm_count*sizeof(efi_80211_suite_selector);
			tail+=used;tail_guest+=used;
		}
		if(net->cipher_count){
			efi_80211_cipher_suite_selector*cipher=(void*)tail;
			description->network.cipher_suite=(void*)tail_guest;
			cipher->cipher_suite_count=net->cipher_count;
			for(unsigned j=0;j<net->cipher_count;j++){
				cipher->cipher_suite_list[j]=(efi_80211_suite_selector){{0x00,0x0f,0xac},net->cipher[j]};
			}
			size_t used=offsetof(efi_80211_cipher_suite_selector,cipher_suite_list)+net->cipher_count*sizeof(efi_80211_suite_selector);
			tail+=used;tail_guest+=used;
		}
	}
	*result=(void*)guest;
	outcome=EFI_SUCCESS;
out:
	if(mapping)shmem_kunmap(mapping);
	if(handles[0].file)file_unref(handles[0].file);
	return outcome;
}

static void write_token(efi_wifi_operation*operation,operation_result result){
	efi_domain*domain=operation->station->state->domain;
	uintn_t token=operation->token;
	switch(operation->kind){
	case EFI_WIFI_OPERATION_SCAN:{
		efi_80211_get_networks_result*networks=NULL;
		efi_status status=result.status;
		if(!status){
			status=build_networks(domain,operation->station,&networks);
			if(status)log_warn("wifi: ScanResults failed: 0x%llx",(unsigned long long)status);
		}
		if(!status&&!networks)status=EFI_NOT_FOUND;
		if(networks){
			uintn_t address=token+offsetof(efi_80211_get_networks_token,result);
			(void)mm_copy_to_user(domain->mm,address,&networks,sizeof(networks));
		}
		uintn_t address=token+offsetof(efi_80211_get_networks_token,status);
		(void)mm_copy_to_user(domain->mm,address,&status,sizeof(status));
		break;
	}
	case EFI_WIFI_OPERATION_CONNECT:{
		efi_80211_connect_network_result_code code=result.result;
		uintn_t address=token+offsetof(efi_80211_connect_network_token,result_code);
		(void)mm_copy_to_user(domain->mm,address,&code,sizeof(code));
		address=token+offsetof(efi_80211_connect_network_token,status);
		(void)mm_copy_to_user(domain->mm,address,&result.status,sizeof(result.status));
		break;
	}
	case EFI_WIFI_OPERATION_DISCONNECT:{
		uintn_t address=token+offsetof(efi_80211_disconnect_network_token,status);
		(void)mm_copy_to_user(domain->mm,address,&result.status,sizeof(result.status));
		break;
	}
	}
}

static void finish_operation(efi_wifi_operation*operation,operation_result result){
	efi_wifi_state*state=operation->station->state;
	efi_domain*domain=state->domain;
	mutex_lock_uninterruptible(&state->lock);
	list_obj_strip(&state->operations,&operation->node);
	state->operation_count--;
	operation->station->busy=false;
	mutex_unlock(&state->lock);
	write_token(operation,result);
	if(operation->has_event){
		(void)efi_event_signal_pin(domain,operation->event);
		efi_event_release(domain,operation->event);
	}
	crypto_memzero(operation->credential,sizeof(operation->credential));
	free(operation);
	efi_domain_unref(domain);
}

static void drop_operation(efi_domain*domain,efi_wifi_operation*operation){
	if(operation->has_event)efi_event_release(domain,operation->event);
	crypto_memzero(operation->credential,sizeof(operation->credential));
	free(operation);
}

static int operation_worker(void*data){
	efi_wifi_operation*operation=data;
	efi_wifi_station*station=operation->station;
	operation_result result={.status=EFI_SUCCESS,.result=connect_success};
	int status=0;
	if(operation->cancelled||station->state->stopping){
		result.status=EFI_ABORTED;
		goto done;
	}
	if(operation->kind==EFI_WIFI_OPERATION_SCAN){
		ipcbus_writer w;
		ipcbus_writer_init(&w,NULL,0);
		if(operation->hidden_count){
			ipcbus_write_map_begin(&w);
			ipcbus_write_key(&w,"ssid");
			ipcbus_write_blob(&w,operation->hidden[0],operation->hidden_len[0]);
			ipcbus_write_map_end(&w);
		}
		status=station_call(station->bus,station->path,"Scan",&w,NULL,0,NULL);
		ipcbus_writer_fini(&w);
		if(status){
			log_warn("wifi: Scan failed: %s",strerror(status));
			result.status=EFI_DEVICE_ERROR;
		}
		else{
			int event=0;
			bool second=false;
			if(!event_wait(operation,"ScanDone",NULL,EFI_WIFI_SCAN_TIMEOUT_MS,&event,&second)){
				log_warn("wifi: ScanDone wait failed");
				result.status=operation->cancelled?EFI_ABORTED:EFI_TIMEOUT;
			}else if(event){
				log_warn("wifi: ScanDone status %d",event);
				result.status=EFI_DEVICE_ERROR;
			}
		}
	}else if(operation->kind==EFI_WIFI_OPERATION_CONNECT){
		ipcbus_writer w;
		ipcbus_writer_init(&w,NULL,0);
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"ssid");ipcbus_write_blob(&w,operation->ssid,operation->ssid_len);
		ipcbus_write_key(&w,"security");ipcbus_write_string(&w,operation->security);
		ipcbus_write_key(&w,"reconnect");ipcbus_write_bool(&w,false);
		if(operation->credential_len){
			ipcbus_write_key(&w,"credential");ipcbus_write_map_begin(&w);
			ipcbus_write_key(&w,"type");ipcbus_write_string(&w,"passphrase");
			ipcbus_write_key(&w,"value");ipcbus_write_blob(&w,operation->credential,operation->credential_len);
			ipcbus_write_map_end(&w);
		}
		ipcbus_write_map_end(&w);
		status=station_call(station->bus,station->path,"Connect",&w,NULL,0,NULL);
		ipcbus_writer_fini(&w);
		if(status){
			log_warn("wifi: Connect failed: %s",strerror(status));
			result.result=connect_failed_reason_unspecified;
			goto done;
		}
		int event=0;
		bool failed=false;
		if(!event_wait(operation,"Connected","ConnectFailed",operation->timeout_ms,&event,&failed)){
			log_warn("wifi: connect wait failed");
			result.result=operation->cancelled?connect_failed_reason_unspecified:connect_failure_timeout;
			goto done;
		}
		result.result=failed?connect_failed_reason_unspecified:connect_success;
	}else{
		status=station_call(station->bus,station->path,"Disconnect",NULL,NULL,0,NULL);
		if(status)result.status=EFI_DEVICE_ERROR;
		else{
			int event=0;
			bool second=false;
			if(!event_wait(operation,"Disconnected",NULL,EFI_WIFI_DISCONNECT_TIMEOUT_MS,&event,&second)&&
				!operation->cancelled&&!station->state->stopping){
				log_warn("wifi: Disconnected wait failed");
				result.status=EFI_TIMEOUT;
			}
		}
	}
done:
	if(!result.status&&operation->kind==EFI_WIFI_OPERATION_CONNECT&&
		result.result!=connect_success&&result.result!=connect_failure_timeout)
		result.status=EFI_SUCCESS;
	if(operation->cancelled||station->state->stopping)result.status=EFI_ABORTED;
	finish_operation(operation,result);
	return 0;
}

static efi_status enqueue(
	efi_domain*domain,efi_wifi_state*state,efi_wifi_station*station,efi_wifi_operation*operation,efi_wifi_operation_kind kind
){
	operation->station=station;
	operation->kind=kind;
	operation->timeout_ms=EFI_WIFI_DEFAULT_CONNECT_TIMEOUT_MS;
	mutex_lock_uninterruptible(&state->lock);
	if(state->stopping||station->busy){
		mutex_unlock(&state->lock);
		efi_status status=state->stopping?EFI_ABORTED:EFI_ACCESS_DENIED;
		drop_operation(domain,operation);
		return status;
	}
	station->busy=true;
	list_obj_add(&state->operations,&operation->node);
	state->operation_count++;
	mutex_unlock(&state->lock);
	efi_domain_ref(domain);
	task*worker=task_create_kernel("efi-wifi",operation_worker,operation);
	if(!worker||task_start(worker)){
		if(worker)task_free(worker);
		mutex_lock_uninterruptible(&state->lock);
		list_obj_strip(&state->operations,&operation->node);
		state->operation_count--;
		station->busy=false;
		mutex_unlock(&state->lock);
		efi_domain_unref(domain);
		drop_operation(domain,operation);
		return EFI_OUT_OF_RESOURCES;
	}
	return EFI_SUCCESS;
}

static efi_wifi_operation*new_operation(efi_domain*domain,uintn_t token){
	efi_wifi_operation*operation=zalloc(sizeof(*operation));
	if(!operation)return NULL;
	operation->token=token;
	uintn_t event=0;
	if(!token||mm_copy_from_user(domain->mm,&event,token,sizeof(event))){
		free(operation);
		return NULL;
	}
	if(event){
		if(efi_event_pin(domain,event,&operation->event)!=EFI_SUCCESS){
			if(operation->event)efi_event_release(domain,operation->event);
			free(operation);
			return NULL;
		}
		if(!(operation->event->type&EVT_NOTIFY_SIGNAL)){
			efi_event_release(domain,operation->event);
			free(operation);
			return NULL;
		}
		operation->has_event=true;
	}
	return operation;
}

efi_status efi_wifi_get_networks(efi_domain*domain,efi_wifi_state*state,efi_wifi_station*station,uintn_t token){
	efi_wifi_operation*operation=new_operation(domain,token);
	if(!operation)return EFI_INVALID_PARAMETER;
	uintn_t data=0;
	(void)mm_copy_from_user(
		domain->mm,&data,token+offsetof(efi_80211_get_networks_token,data),sizeof(data)
	);
	if(data){
		uint32_t count=0;
		if(mm_copy_from_user(domain->mm,&count,(uintn_t)data+offsetof(efi_80211_get_networks_data,num_of_ssid),sizeof(count))){
			drop_operation(domain,operation);
			return EFI_INVALID_PARAMETER;
		}
		if(count>EFI_WIFI_HIDDEN_LIMIT){
			drop_operation(domain,operation);
			return EFI_INVALID_PARAMETER;
		}
		for(unsigned i=0;i<count;i++){
			efi_80211_ssid ssid;
			uintn_t address=(uintn_t)data+offsetof(efi_80211_get_networks_data,ssid_list)+i*sizeof(ssid);
			if(mm_copy_from_user(domain->mm,&ssid,address,sizeof(ssid))||ssid.ssid_len>32){
				drop_operation(domain,operation);
				return EFI_INVALID_PARAMETER;
			}
			memcpy(operation->hidden[i],ssid.ssid,ssid.ssid_len);
			operation->hidden_len[i]=ssid.ssid_len;
			operation->hidden_count++;
		}
	}
	return enqueue(domain,state,station,operation,EFI_WIFI_OPERATION_SCAN);
}

static bool set_security(char*security,size_t size,const char*name){
	size_t len=strlen(name);
	if(len>=size)return false;
	memcpy(security,name,len+1);
	return true;
}

static bool network_security(
	efi_domain*domain,const efi_80211_network*network,char*security,size_t size,uint8_t*ssid,size_t*ssid_len
){
	if(network->ssid.ssid_len>32||!network->ssid.ssid_len)return false;
	memcpy(ssid,network->ssid.ssid,network->ssid.ssid_len);
	*ssid_len=network->ssid.ssid_len;
	if(!set_security(security,size,"open"))return false;
	if(!network->akm_suite)return true;
	uint16_t count=0;
	if(mm_copy_from_user(domain->mm,&count,(uintn_t)network->akm_suite,sizeof(count)))return false;
	if(count>16)return false;
	for(unsigned i=0;i<count;i++){
		efi_80211_suite_selector suite;
		uintn_t address=(uintn_t)network->akm_suite+offsetof(efi_80211_akm_suite_selector,akm_suite_list)+
			i*sizeof(suite);
		if(mm_copy_from_user(domain->mm,&suite,address,sizeof(suite)))return false;
		if(suite.oui[0]||suite.oui[1]!=0x0f||suite.oui[2]!=0xac)continue;
		if(suite.suite_type==1)return false;
		if(suite.suite_type==2||suite.suite_type==4)return set_security(security,size,"psk");
		if(suite.suite_type==6)return set_security(security,size,"psk-sha256");
		if(suite.suite_type==8||suite.suite_type==9)return set_security(security,size,"sae");
	}
	return false;
}

efi_status efi_wifi_connect_network(efi_domain*domain,efi_wifi_state*state,efi_wifi_station*station,uintn_t token){
	efi_80211_connect_network_data data;
	efi_80211_connect_network_data*data_address=NULL;
	efi_80211_network network;
	if(!token||mm_copy_from_user(
		domain->mm,&data_address,token+offsetof(efi_80211_connect_network_token,data),sizeof(data_address)
	)||!data_address||mm_copy_from_user(domain->mm,&data,(uintn_t)data_address,sizeof(data))||
		!data.network||mm_copy_from_user(domain->mm,&network,(uintn_t)data.network,sizeof(network))){
		return EFI_INVALID_PARAMETER;
	}
	efi_wifi_operation*operation=new_operation(domain,token);
	if(!operation)return EFI_INVALID_PARAMETER;
	if(!network_security(domain,&network,operation->security,sizeof(operation->security),operation->ssid,&operation->ssid_len)){
		drop_operation(domain,operation);
		return EFI_UNSUPPORTED;
	}
	if(strcmp(operation->security,"open")){
		mutex_lock_uninterruptible(&state->lock);
		bool match=station->credential.passphrase_len!=0&&
			(!station->credential.ssid_len||(station->credential.ssid_len==operation->ssid_len&&
			!memcmp(station->credential.ssid,operation->ssid,operation->ssid_len)));
		if(match){
			memcpy(operation->credential,station->credential.passphrase,station->credential.passphrase_len);
			operation->credential_len=station->credential.passphrase_len;
		}
		mutex_unlock(&state->lock);
		if(!match){
			drop_operation(domain,operation);
			return EFI_INVALID_PARAMETER;
		}
	}
	operation->timeout_ms=data.failure_timeout?data.failure_timeout*1000:EFI_WIFI_DEFAULT_CONNECT_TIMEOUT_MS;
	if(operation->timeout_ms>60000)operation->timeout_ms=60000;
	return enqueue(domain,state,station,operation,EFI_WIFI_OPERATION_CONNECT);
}

efi_status efi_wifi_disconnect_network(efi_domain*domain,efi_wifi_state*state,efi_wifi_station*station,uintn_t token){
	efi_wifi_operation*operation=new_operation(domain,token);
	if(!operation)return EFI_INVALID_PARAMETER;
	return enqueue(domain,state,station,operation,EFI_WIFI_OPERATION_DISCONNECT);
}
