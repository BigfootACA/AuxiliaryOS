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

void efi_wifi_operation_scrub(efi_wifi_operation*operation){
	if(operation)crypto_memzero(operation,sizeof(*operation));
}

static void drop_operation(efi_domain*domain,efi_wifi_operation*operation);

#ifdef CONFIG_FULL_SELFTEST
static bool fail_scan_cancel;
static bool fail_scan_reply;
static bool hold_scan_drain,scan_drain_held;
static unsigned scan_cancel_attempts;

void efi_wifi_test_fail_scan_cancel(bool fail){
	if(fail)__atomic_store_n(&scan_cancel_attempts,0,__ATOMIC_RELEASE);
	__atomic_store_n(&fail_scan_cancel,fail,__ATOMIC_RELEASE);
}

unsigned efi_wifi_test_scan_cancel_attempts(void){
	return __atomic_load_n(&scan_cancel_attempts,__ATOMIC_ACQUIRE);
}

void efi_wifi_test_fail_scan_reply(void){__atomic_store_n(&fail_scan_reply,true,__ATOMIC_RELEASE);}
void efi_wifi_test_hold_scan_drain(bool hold){__atomic_store_n(&hold_scan_drain,hold,__ATOMIC_RELEASE);}
bool efi_wifi_test_scan_drain_held(void){return __atomic_load_n(&scan_drain_held,__ATOMIC_ACQUIRE);}
#endif

bool efi_wifi_operation_cancelled(efi_wifi_operation*operation){
	if(__atomic_load_n(&operation->cancelled,__ATOMIC_ACQUIRE))return true;
	efi_wifi_state*state=operation->station->state;
	if(__atomic_load_n(&state->stopping,__ATOMIC_ACQUIRE)){
		log_info("wifi: operation %u token %llx cancelled by Runtime teardown",
			(unsigned)operation->kind,(unsigned long long)operation->token);
		__atomic_store_n(&operation->cancelled,true,__ATOMIC_RELEASE);
		return true;
	}
	if(__atomic_load_n(&operation->station->removed,__ATOMIC_ACQUIRE)){
		log_info("wifi: operation %u token %llx cancelled by station removal",
			(unsigned)operation->kind,(unsigned long long)operation->token);
		__atomic_store_n(&operation->cancelled,true,__ATOMIC_RELEASE);
		return true;
	}
	if(!mm_user_pages_valid(operation->token_pages)){
		log_info("wifi: operation %u token %llx cancelled by token invalidation",
			(unsigned)operation->kind,(unsigned long long)operation->token);
		__atomic_store_n(&operation->cancelled,true,__ATOMIC_RELEASE);
		return true;
	}
	if(operation->has_event){
		spinlock_lock(&state->domain->event_lock);
		bool closed=operation->event->closed;
		spinlock_unlock(&state->domain->event_lock);
		if(closed){
			log_info("wifi: operation %u token %llx cancelled by event close",
				(unsigned)operation->kind,(unsigned long long)operation->token);
			__atomic_store_n(&operation->cancelled,true,__ATOMIC_RELEASE);
			return true;
		}
	}
	return false;
}

static bool token_pin_range(
	efi_domain*domain,uintn_t token,size_t size,mm_user_pages**pages,size_t*offset
){
	if(!token||token%_Alignof(efi_status)||!size||token<VIRT_USER_START||
		size>VIRT_USER_END||token>VIRT_USER_END-size)return false;
	uintn_t end=token+size;
	if(end>UINTN_MAX-(PAGE_SIZE-1))return false;
	uintn_t start=round_down(token,PAGE_SIZE),rounded_end=round_up(end,PAGE_SIZE);
	if(rounded_end<=start||rounded_end>VIRT_USER_END||
		!efi_provider_user_range(domain->mm,token,size,VM_READ|VM_WRITE)||
		!efi_provider_user_range(domain->mm,start,rounded_end-start,VM_READ|VM_WRITE))return false;
	*pages=mm_user_pages_pin(domain->mm,start,rounded_end-start,MM_PIN_READ|MM_PIN_WRITE);
	if(!*pages)return false;
	*offset=token-start;
	return true;
}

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
	return r?r:status<0?-status:status;
}

#if defined(CONFIG_FULL_SELFTEST)&&CONFIG_FULL_SELFTEST
unsigned efi_wifi_test_scan_joins,efi_wifi_test_stale_scan_events;
#define scan_test_count(counter) __atomic_add_fetch(&(counter),1,__ATOMIC_RELEASE)
#else
#define scan_test_count(counter) ((void)0)
#endif

/* A nonzero cookie accepts only the events of that scan; a cancelled scan's late ScanDone is dropped. */
static bool event_wait(
	efi_wifi_operation*operation,const char*type,const char*second,unsigned timeout_ms,
	int*event_status,bool*was_second,uint64_t scan_cookie,bool drain
){
	uint64_t deadline=timer_read_milliseconds()+timeout_ms;
	*was_second=false;
	for(;;){
		if(!drain&&efi_wifi_operation_cancelled(operation))return false;
		uint64_t now=timer_read_milliseconds();
		if(now>=deadline)return false;
		struct ipcbus_recv_ent ents[8];
		size_t count=0;
		unsigned wait=deadline-now>EFI_WIFI_POLL_MS?EFI_WIFI_POLL_MS:(unsigned)(deadline-now);
		int r=ipcbus_kconn_recv(operation->station->bus,NULL,0,ents,ARRAY_SIZE(ents),wait,&count);
		if(r){task_msleep(1);continue;}
		uint32_t release[8];
		size_t nrelease=0;
		bool matched=false;
		for(size_t i=0;i<count;i++){
			ipcbus_view value=ipcbus_kconn_value(operation->station->bus,&ents[i]);
			const char*name=ipcbus_view_string(ipcbus_view_get(value,"type"),NULL);
			int64_t status=0,event_cookie=0;
			if(!name||(strcmp(name,type)&&(!second||strcmp(name,second)))){
				release[nrelease++]=ents[i].handle;
				continue;
			}
			if(scan_cookie&&(!ipcbus_view_int(ipcbus_view_get(value,"scan_cookie"),&event_cookie)||
				(uint64_t)event_cookie!=scan_cookie)){
				log_debug("wifi: dropping %s of scan %lld, waiting for %llu",name,
					(long long)event_cookie,(unsigned long long)scan_cookie);
				scan_test_count(efi_wifi_test_stale_scan_events);
			}else{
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

static int cancel_scan(efi_wifi_operation*operation,uint64_t cookie){
	ipcbus_writer writer;

	#ifdef CONFIG_FULL_SELFTEST
	if(__atomic_load_n(&fail_scan_cancel,__ATOMIC_ACQUIRE)){
		__atomic_add_fetch(&scan_cancel_attempts,1,__ATOMIC_RELEASE);
		return EIO;
	}
	#endif
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"cookie");
	ipcbus_write_int(&writer,cookie);
	ipcbus_write_key(&writer,"instance");
	ipcbus_write_int(&writer,cfg80211_scan_tracker_instance(operation->station->scan_tracker));
	ipcbus_write_map_end(&writer);
	int status=station_call(operation->station->bus,operation->station->path,
		"CancelScan",&writer,NULL,0,NULL);

	ipcbus_writer_fini(&writer);
	return status;
}

typedef enum scan_ie_search_status{
	SCAN_IE_NOT_FOUND,
	SCAN_IE_FOUND,
	SCAN_IE_MALFORMED,
}scan_ie_search_status;

static scan_ie_search_status find_ie(
	const uint8_t*ies,size_t length,uint8_t id,const uint8_t**value,size_t*size
){
	bool found=false;
	if(length&&!ies)return SCAN_IE_MALFORMED;
	for(size_t offset=0;offset<length;){
		if(length-offset<2)return SCAN_IE_MALFORMED;
		size_t element_size=ies[offset+1];
		if(element_size>length-offset-2)return SCAN_IE_MALFORMED;
		if(ies[offset]==id){
			if(found)return SCAN_IE_MALFORMED;
			*value=ies+offset+2;
			*size=element_size;
			found=true;
		}
		offset+=element_size+2;
	}
	return found?SCAN_IE_FOUND:SCAN_IE_NOT_FOUND;
}

static efi_wifi_scan_ie_status parse_rsn(
	const uint8_t*rsn,size_t length,efi_wifi_scan_security*security
){
	efi_wifi_scan_security parsed={0};
	if(length<8)return EFI_WIFI_SCAN_IE_MALFORMED;
	if(rsn[0]!=1||rsn[1])return EFI_WIFI_SCAN_IE_UNSUPPORTED;
	size_t offset=2+4;
	if(length-offset<2)return EFI_WIFI_SCAN_IE_MALFORMED;
	unsigned count=(unsigned)rsn[offset]|((unsigned)rsn[offset+1]<<8);
	offset+=2;
	if(!count||count>(length-offset)/4)return EFI_WIFI_SCAN_IE_MALFORMED;
	for(unsigned i=0;i<count;i++,offset+=4)
		if(rsn[offset]==0&&rsn[offset+1]==0x0f&&rsn[offset+2]==0xac&&
			rsn[offset+3]==4&&
			parsed.cipher_count<ARRAY_SIZE(parsed.cipher))
			parsed.cipher[parsed.cipher_count++]=rsn[offset+3];
	if(length-offset<2)return EFI_WIFI_SCAN_IE_MALFORMED;
	count=(unsigned)rsn[offset]|((unsigned)rsn[offset+1]<<8);
	offset+=2;
	if(!count||count>(length-offset)/4)return EFI_WIFI_SCAN_IE_MALFORMED;
	for(unsigned i=0;i<count;i++,offset+=4){
		if(rsn[offset]||rsn[offset+1]!=0x0f||rsn[offset+2]!=0xac)continue;
		uint8_t type=rsn[offset+3];
		if(type==2||type==4||type==6||type==8||type==9){
			if(parsed.akm_count<ARRAY_SIZE(parsed.akm))parsed.akm[parsed.akm_count++]=type;
		}
	}
	if(offset<length){
		if(length-offset<2)return EFI_WIFI_SCAN_IE_MALFORMED;
		offset+=2;
		if(offset<length){
			if(length-offset<2)return EFI_WIFI_SCAN_IE_MALFORMED;
			count=(unsigned)rsn[offset]|((unsigned)rsn[offset+1]<<8);
			offset+=2;
			if(count>(length-offset)/16)return EFI_WIFI_SCAN_IE_MALFORMED;
			offset+=(size_t)count*16;
			if(offset<length){
				if(length-offset!=4)return EFI_WIFI_SCAN_IE_MALFORMED;
				offset+=4;
			}
		}
	}
	if(offset!=length)return EFI_WIFI_SCAN_IE_MALFORMED;
	if(!parsed.akm_count||!parsed.cipher_count)return EFI_WIFI_SCAN_IE_UNSUPPORTED;
	*security=parsed;
	return EFI_WIFI_SCAN_IE_SUPPORTED;
}

efi_wifi_scan_ie_status efi_wifi_parse_scan_ies(
	const uint8_t*ies,size_t length,efi_wifi_scan_security*security
){
	if(!security)return EFI_WIFI_SCAN_IE_MALFORMED;
	memzero(security,sizeof(*security));
	const uint8_t*rsn=NULL;
	size_t rsn_length=0;
	scan_ie_search_status search=find_ie(ies,length,48,&rsn,&rsn_length);
	if(search==SCAN_IE_MALFORMED)return EFI_WIFI_SCAN_IE_MALFORMED;
	if(search==SCAN_IE_NOT_FOUND)return EFI_WIFI_SCAN_IE_OPEN;
	return parse_rsn(rsn,rsn_length,security);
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
	efi_wifi_scan_security security;
	efi_wifi_scan_ie_status ie_status=efi_wifi_parse_scan_ies(ies,length,&security);
	if(ie_status==EFI_WIFI_SCAN_IE_MALFORMED){
		log_warn("wifi: skipping BSS with malformed information elements");
		return false;
	}
	if(ie_status==EFI_WIFI_SCAN_IE_UNSUPPORTED){
		log_warn("wifi: skipping secured BSS with unsupported RSN security");
		return false;
	}
	memcpy(net->akm,security.akm,sizeof(net->akm));
	net->akm_count=security.akm_count;
	memcpy(net->cipher,security.cipher,sizeof(net->cipher));
	net->cipher_count=security.cipher_count;
	return true;
}

static size_t network_bytes(const struct scan_net*net){
	size_t size=0;
	if(net->akm_count)size+=offsetof(efi_80211_akm_suite_selector,akm_suite_list)+net->akm_count*sizeof(efi_80211_suite_selector);
	if(net->cipher_count)size+=offsetof(efi_80211_cipher_suite_selector,cipher_suite_list)+net->cipher_count*sizeof(efi_80211_suite_selector);
	return size;
}

static efi_status build_networks(efi_domain*domain,efi_wifi_station*station,efi_80211_get_networks_result**result){
	uint64_t*reply=zalloc(128*sizeof(*reply));
	ipcbus_khandle handles[1]={{0}};
	size_t handle_count=0,reply_len=0;
	int status=0,r;
	shmem_kmapping*mapping=NULL;
	void*address=NULL;
	efi_status outcome=EFI_DEVICE_ERROR;
	if(!reply)return EFI_OUT_OF_RESOURCES;
	r=ipcbus_kconn_call_handles(
		station->bus,station->path,"ScanResults",NULL,0,NULL,0,reply,128*sizeof(*reply),&reply_len,&status,2000,
		handles,ARRAY_SIZE(handles),&handle_count
	);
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
	free(reply);
	return outcome;
}

#ifdef CONFIG_FULL_SELFTEST
static void(*token_publish_hook)(void*);
static void*token_publish_hook_data;

void efi_wifi_test_set_token_publish_hook(void(*hook)(void*),void*data){
	__atomic_store_n(&token_publish_hook_data,data,__ATOMIC_RELAXED);
	__atomic_store_n(&token_publish_hook,hook,__ATOMIC_RELEASE);
}

static void token_publish_notify(void){
	void(*hook)(void*context)=__atomic_load_n(&token_publish_hook,__ATOMIC_ACQUIRE);
	if(hook)hook(__atomic_load_n(&token_publish_hook_data,__ATOMIC_RELAXED));
}
#else
#define token_publish_notify() ((void)0)
#endif

#if defined(CONFIG_FULL_SELFTEST)&&CONFIG_FULL_SELFTEST
static void(*finish_hook)(void*);
static void*finish_hook_data;

void efi_wifi_test_set_finish_hook(void(*hook)(void*),void*data){
	__atomic_store_n(&finish_hook_data,data,__ATOMIC_RELAXED);
	__atomic_store_n(&finish_hook,hook,__ATOMIC_RELEASE);
}

static void finish_notify(void){
	void(*hook)(void*context)=__atomic_load_n(&finish_hook,__ATOMIC_ACQUIRE);
	if(hook)hook(__atomic_load_n(&finish_hook_data,__ATOMIC_RELAXED));
}
#else
#define finish_notify() ((void)0)
#endif

static bool token_range_writable_locked(efi_wifi_operation*operation,size_t offset,size_t size){
	if(offset>operation->token_size||size>operation->token_size-offset||
		!mm_user_pages_allows_write(operation->token_pages))return false;
	size_t absolute=operation->token_offset+offset;
	size_t remaining=size;
	while(remaining){
		size_t index=absolute/PAGE_SIZE,page_offset=absolute%PAGE_SIZE;
		size_t bytes=MIN(remaining,PAGE_SIZE-page_offset);
		if(mm_user_pages_phys(operation->token_pages,index)==UINTN_MAX||
			!mm_user_pages_page_writable(operation->token_pages,index))return false;
		absolute+=bytes;
		remaining-=bytes;
	}
	return true;
}

static bool write_pinned_token_locked(
	efi_wifi_operation*operation,size_t offset,const void*data,size_t size
){
	if(!token_range_writable_locked(operation,offset,size))return false;
	size_t absolute=operation->token_offset+offset;
	const uint8_t*source=data;
	while(size){
		size_t index=absolute/PAGE_SIZE,page_offset=absolute%PAGE_SIZE;
		size_t bytes=MIN(size,PAGE_SIZE-page_offset);
		uintn_t physical=mm_user_pages_phys(operation->token_pages,index);
		memcpy((uint8_t*)mm_phys_to_virt(physical)+page_offset,source,bytes);
		absolute+=bytes;
		source+=bytes;
		size-=bytes;
	}
	return true;
}

static bool write_pinned_status_locked(efi_wifi_operation*operation,size_t offset,efi_status status){
	if(offset%_Alignof(efi_status)||!token_range_writable_locked(operation,offset,sizeof(status)))return false;
	size_t absolute=operation->token_offset+offset;
	size_t index=absolute/PAGE_SIZE,page_offset=absolute%PAGE_SIZE;
	if(page_offset>PAGE_SIZE-sizeof(status))return false;
	uintn_t physical=mm_user_pages_phys(operation->token_pages,index);
	if(physical==UINTN_MAX)return false;
	efi_status*destination=(void*)((uint8_t*)mm_phys_to_virt(physical)+page_offset);
	__atomic_store_n(destination,status,__ATOMIC_RELEASE);
	return true;
}

/* Status is the aligned final commit; failed stores change nothing. */
/* Callers wait for Event before reading token fields. */
static bool write_token(efi_wifi_operation*operation,operation_result result){
	efi_domain*domain=operation->station->state->domain;
	bool wrote=false;
	if(operation->kind==EFI_WIFI_OPERATION_SCAN){
		efi_80211_get_networks_result*networks=NULL;
		efi_status status=result.status;
		bool result_written=false,result_cleared=false,token_valid=false;
		if(!status){
			status=build_networks(domain,operation->station,&networks);
			if(status)log_warn("wifi: ScanResults failed: 0x%llx",(unsigned long long)status);
		}
		if(!status&&!networks)status=EFI_NOT_FOUND;
		operation->result=(uintn_t)networks;
		uintn_t address=status?0:(uintn_t)networks;
		spinlock_lock(&domain->mm->lock);
		token_valid=mm_user_pages_valid(operation->token_pages);
		if(token_valid)result_written=write_pinned_token_locked(
				operation,offsetof(efi_80211_get_networks_token,result),
				&address,sizeof(address)
			);
		if(!result_written)status=EFI_INVALID_PARAMETER;
		spinlock_unlock(&domain->mm->lock);
		if(token_valid)token_publish_notify();
		if(token_valid){
			spinlock_lock(&domain->mm->lock);
			if(mm_user_pages_valid(operation->token_pages)){
				if(result_written)wrote=write_pinned_status_locked(
					operation,offsetof(efi_80211_get_networks_token,status),status
				);
				else (void)write_pinned_status_locked(
					operation,offsetof(efi_80211_get_networks_token,status),status
				);
				if(result_written&&!wrote){
					uintn_t empty=0;
					result_cleared=write_pinned_token_locked(
						operation,offsetof(efi_80211_get_networks_token,result),
						&empty,sizeof(empty)
					);
				}
			}
			spinlock_unlock(&domain->mm->lock);
		}
		if(wrote&&!status)operation->result=0;
		else if(result_written&&!result_cleared){
			if(operation->result)log_warn("wifi: retaining published scan result after token write failure");
			operation->result=0;
		}
	}else if(operation->kind==EFI_WIFI_OPERATION_CONNECT){
		efi_80211_connect_network_result_code code=result.result;
		efi_status status=result.status;
		bool code_written=false,token_valid=false;
		spinlock_lock(&domain->mm->lock);
		token_valid=mm_user_pages_valid(operation->token_pages);
		if(token_valid)code_written=write_pinned_token_locked(
				operation,offsetof(efi_80211_connect_network_token,result_code),
				&code,sizeof(code)
			);
		if(!code_written)status=EFI_INVALID_PARAMETER;
		spinlock_unlock(&domain->mm->lock);
		if(token_valid)token_publish_notify();
		if(token_valid){
			spinlock_lock(&domain->mm->lock);
			if(mm_user_pages_valid(operation->token_pages)){
				if(code_written)wrote=write_pinned_status_locked(
					operation,offsetof(efi_80211_connect_network_token,status),status
				);
				else (void)write_pinned_status_locked(
					operation,offsetof(efi_80211_connect_network_token,status),status
				);
			}
			spinlock_unlock(&domain->mm->lock);
		}
	}else{
		spinlock_lock(&domain->mm->lock);
		if(mm_user_pages_valid(operation->token_pages))
			wrote=write_pinned_status_locked(
				operation,offsetof(efi_80211_disconnect_network_token,status),result.status
			);
		spinlock_unlock(&domain->mm->lock);
	}
	if(operation->result){
		if(efi_domain_free_pool(domain,operation->result)!=EFI_SUCCESS)
			log_error("wifi: unable to release an unpublished scan result");
		operation->result=0;
	}
	return wrote;
}

static void finish_operation(efi_wifi_operation*operation,operation_result result){
	efi_wifi_state*state=operation->station->state;
	efi_domain*domain=state->domain;
	efi_wifi_station*station=operation->station;
	if(efi_wifi_operation_cancelled(operation))result.status=EFI_ABORTED;
	bool status_written=write_token(operation,result);
	if(!status_written)log_warn("wifi: unable to publish operation completion token");
	if(operation->has_event&&status_written){
		(void)efi_event_signal_pin(domain,operation->event);
	}
	if(operation->token_pages){
		mm_user_pages_unref(operation->token_pages);
		operation->token_pages=NULL;
	}
	mutex_lock_uninterruptible(&state->lock);
	list_obj_strip(&state->operations,&operation->node);
	station->busy=false;
	mutex_unlock(&state->lock);
	if(operation->has_event){
		efi_event_release(domain,operation->event);
		operation->event=NULL;
		operation->has_event=false;
	}
	efi_wifi_station_put(station);
	efi_wifi_operation_scrub(operation);
	free(operation);
	mutex_lock_uninterruptible(&state->lock);
	state->operation_count--;
	mutex_unlock(&state->lock);
	efi_domain_unref(domain);
}

void efi_wifi_test_finish_operation(
	efi_wifi_operation*operation,efi_status status,efi_80211_connect_network_result_code result
){
	finish_operation(operation,(operation_result){.status=status,.result=result});
}

static void drop_operation(efi_domain*domain,efi_wifi_operation*operation){
	if(operation->has_event)efi_event_release(domain,operation->event);
	if(operation->token_pages)mm_user_pages_unref(operation->token_pages);
	if(operation->result&&efi_domain_free_pool(domain,operation->result)!=EFI_SUCCESS)
		log_error("wifi: unable to release a scan result");
	if(operation->station)efi_wifi_station_put(operation->station);
	efi_wifi_operation_scrub(operation);
	free(operation);
}

static int scan_state(efi_wifi_station*station,bool*scanning,int64_t*cookie){
	uint8_t storage[1024];
	size_t length=0;
	int r=ipcbus_kproperty_get(station->path,"State",storage,sizeof(storage),&length,NULL);
	if(r)return r;
	ipcbus_view view=ipcbus_view_root(storage,length,NULL);
	return ipcbus_view_bool(ipcbus_view_get(view,"scanning"),scanning)&&
		ipcbus_view_int(ipcbus_view_get(view,"scan_cookie"),cookie)?0:EPROTO;
}

static efi_status scan_networks(efi_wifi_operation*operation){
	efi_wifi_station*station=operation->station;
	for(unsigned attempt=0;attempt<EFI_WIFI_SCAN_ATTEMPTS;attempt++){
		if(efi_wifi_operation_cancelled(operation))return EFI_ABORTED;
		ipcbus_writer writer;
		uint64_t reply[16];
		size_t reply_size=0;
		uint64_t before=cfg80211_scan_tracker_started(station->scan_tracker),started;
		int64_t cookie=0;
		bool scanning=false,joined=false;
		int event=0;
		bool second=false;
		bool scan_reply_failed=false;
		ipcbus_writer_init(&writer,NULL,0);
		ipcbus_write_map_begin(&writer);
		ipcbus_write_key(&writer,"instance");
		ipcbus_write_int(&writer,cfg80211_scan_tracker_instance(station->scan_tracker));
		if(operation->hidden_count){
			ipcbus_write_key(&writer,"ssid");
			ipcbus_write_blob(&writer,operation->hidden[0],operation->hidden_len[0]);
		}
		ipcbus_write_map_end(&writer);
		int status=station_call(station->bus,station->path,"Scan",&writer,reply,sizeof(reply),&reply_size);
#ifdef CONFIG_FULL_SELFTEST
		if(__atomic_exchange_n(&fail_scan_reply,false,__ATOMIC_ACQ_REL))status=EIO;
#endif
		ipcbus_writer_fini(&writer);
		started=cfg80211_scan_tracker_started(station->scan_tracker);
		joined=status==EBUSY;
		if(joined){
			status=scan_state(station,&scanning,&cookie);
			if(!status&&!scanning)continue;
		}else if(!status&&!ipcbus_view_int(ipcbus_view_root(reply,reply_size,NULL),&cookie))status=EPROTO;
		if(!status&&cookie<=0)status=EPROTO;
		efi_status result=EFI_SUCCESS;
		if(status){
			log_warn("wifi: Scan failed: %s",strerror(status));
			if(started>before){
				cookie=(int64_t)started;
				result=EFI_DEVICE_ERROR;
				scan_reply_failed=true;
				goto drain_scan;
			}
			else return EFI_DEVICE_ERROR;
		}
		if(joined){
			log_debug("wifi: joining scan %lld",(long long)cookie);
			scan_test_count(efi_wifi_test_scan_joins);
		}
		if(!event_wait(operation,"ScanDone",NULL,EFI_WIFI_SCAN_TIMEOUT_MS,&event,&second,
			(uint64_t)cookie,false)){
			log_warn("wifi: ScanDone wait failed");
			result=efi_wifi_operation_cancelled(operation)?EFI_ABORTED:EFI_TIMEOUT;
drain_scan:
#ifdef CONFIG_FULL_SELFTEST
			if(__atomic_load_n(&hold_scan_drain,__ATOMIC_ACQUIRE)){
				__atomic_store_n(&scan_drain_held,true,__ATOMIC_RELEASE);
				while(__atomic_load_n(&hold_scan_drain,__ATOMIC_ACQUIRE))task_yield();
				__atomic_store_n(&scan_drain_held,false,__ATOMIC_RELEASE);
			}
#endif
			uint64_t deadline=timer_read_milliseconds()+EFI_WIFI_SCAN_DRAIN_TIMEOUT_MS;
			while(!cfg80211_scan_tracker_completed(station->scan_tracker,(uint64_t)cookie)){
				int cancel_status=cancel_scan(operation,(uint64_t)cookie);
				if(cancel_status&&cancel_status!=EINPROGRESS)result=EFI_DEVICE_ERROR;
				if(cfg80211_scan_tracker_completed(station->scan_tracker,(uint64_t)cookie))break;
				uint64_t now=timer_read_milliseconds();
				if(now>=deadline){
					log_error("wifi: scan cancellation did not complete before timeout");
					if(!scan_reply_failed)result=EFI_TIMEOUT;
					break;
				}
				unsigned wait=(unsigned)MIN((uint64_t)EFI_WIFI_POLL_MS,deadline-now);
				(void)event_wait(operation,"ScanDone",NULL,wait,&event,&second,(uint64_t)cookie,true);
			}
			return result;
		}
		if(!cfg80211_scan_tracker_completed(station->scan_tracker,(uint64_t)cookie)){
			result=EFI_DEVICE_ERROR;
			goto drain_scan;
		}
		if(event){
			log_warn("wifi: ScanDone status %d",event);
			return EFI_DEVICE_ERROR;
		}
		if(!joined||!operation->hidden_count)return EFI_SUCCESS;
	}
	log_warn("wifi: Scan stayed busy");
	return EFI_DEVICE_ERROR;
}

static int operation_worker(void*data){
	efi_wifi_operation*operation=data;
	efi_wifi_station*station=operation->station;
	operation_result result={.status=EFI_SUCCESS,.result=connect_success};
	int status=0;
	if(efi_wifi_operation_cancelled(operation)){
		result.status=EFI_ABORTED;
		goto done;
	}
	if(operation->kind==EFI_WIFI_OPERATION_SCAN)result.status=scan_networks(operation);
	else if(operation->kind==EFI_WIFI_OPERATION_CONNECT){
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
		if(!event_wait(operation,"Connected","ConnectFailed",operation->timeout_ms,&event,&failed,0,false)){
			log_warn("wifi: connect wait failed");
			result.result=efi_wifi_operation_cancelled(operation)?connect_failed_reason_unspecified:connect_failure_timeout;
			goto done;
		}
		result.result=failed?connect_failed_reason_unspecified:connect_success;
	}else{
		status=station_call(station->bus,station->path,"Disconnect",NULL,NULL,0,NULL);
		if(status)result.status=EFI_DEVICE_ERROR;
		else{
			int event=0;
			bool second=false;
			if(!event_wait(operation,"Disconnected",NULL,EFI_WIFI_DISCONNECT_TIMEOUT_MS,&event,&second,0,false)&&
					!efi_wifi_operation_cancelled(operation)){
				log_warn("wifi: Disconnected wait failed");
				result.status=EFI_TIMEOUT;
			}
		}
	}
done:
	finish_notify();
	if(!result.status&&operation->kind==EFI_WIFI_OPERATION_CONNECT&&
		result.result!=connect_success&&result.result!=connect_failure_timeout)
		result.status=EFI_SUCCESS;
	if(efi_wifi_operation_cancelled(operation))result.status=EFI_ABORTED;
	finish_operation(operation,result);
	return 0;
}

static efi_status enqueue(
	efi_domain*domain,efi_wifi_state*state,efi_wifi_station*station,efi_wifi_operation*operation,efi_wifi_operation_kind kind
){
	operation->kind=kind;
	operation->timeout_ms=EFI_WIFI_DEFAULT_CONNECT_TIMEOUT_MS;
	mutex_lock_uninterruptible(&state->lock);
	if(state->stopping||station->removed||station->busy){
		mutex_unlock(&state->lock);
		efi_status status=state->stopping?EFI_ABORTED:station->removed?EFI_NOT_FOUND:EFI_ACCESS_DENIED;
		drop_operation(domain,operation);
		return status;
	}
	station->refs++;
	operation->station=station;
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
		station->busy=false;
		mutex_unlock(&state->lock);
		drop_operation(domain,operation);
		mutex_lock_uninterruptible(&state->lock);
		state->operation_count--;
		mutex_unlock(&state->lock);
		efi_domain_unref(domain);
		return EFI_OUT_OF_RESOURCES;
	}
	return EFI_SUCCESS;
}

static efi_wifi_operation*new_operation(efi_domain*domain,uintn_t token,size_t token_size){
	efi_wifi_operation*operation=zalloc(sizeof(*operation));
	if(!operation)return NULL;
	operation->token=token;
	operation->token_size=token_size;
	if(!token_pin_range(domain,token,token_size,&operation->token_pages,&operation->token_offset)){
		drop_operation(domain,operation);
		return NULL;
	}
	uintn_t event=0;
	if(!token||mm_copy_from_user(domain->mm,&event,token,sizeof(event))){
		drop_operation(domain,operation);
		return NULL;
	}
	if(event){
		if(efi_event_pin(domain,event,&operation->event)!=EFI_SUCCESS){
			drop_operation(domain,operation);
			return NULL;
		}
		operation->has_event=true;
		if(!(operation->event->type&EVT_NOTIFY_SIGNAL)){
			drop_operation(domain,operation);
			return NULL;
		}
	}
	return operation;
}

efi_status efi_wifi_get_networks(efi_domain*domain,efi_wifi_state*state,efi_wifi_station*station,uintn_t token){
	efi_wifi_operation*operation=new_operation(domain,token,sizeof(efi_80211_get_networks_token));
	if(!operation)return EFI_INVALID_PARAMETER;
	uintn_t data=0;
	if(mm_copy_from_user(
		domain->mm,&data,token+offsetof(efi_80211_get_networks_token,data),sizeof(data)
	)){
		drop_operation(domain,operation);
		return EFI_INVALID_PARAMETER;
	}
	if(data){
		uint32_t count=0;
		uintn_t header=offsetof(efi_80211_get_networks_data,ssid_list);
		if(!efi_provider_user_range(domain->mm,data,header,VM_READ)||
			mm_copy_from_user(domain->mm,&count,data+offsetof(efi_80211_get_networks_data,num_of_ssid),sizeof(count))){
			drop_operation(domain,operation);
			return EFI_INVALID_PARAMETER;
		}
		if(count>EFI_WIFI_HIDDEN_LIMIT){
			drop_operation(domain,operation);
			return EFI_INVALID_PARAMETER;
		}
		size_t bytes=header+(size_t)count*sizeof(efi_80211_ssid);
		if(!efi_provider_user_range(domain->mm,data,bytes,VM_READ)){
			drop_operation(domain,operation);
			return EFI_INVALID_PARAMETER;
		}
		for(unsigned i=0;i<count;i++){
			efi_80211_ssid ssid;
			uintn_t address=data+header+i*sizeof(ssid);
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

static efi_status read_suite_list(
	efi_domain*domain,uintn_t address,size_t list_offset,efi_80211_suite_selector*suites,size_t*count
){
	*count=0;
	if(!address)return EFI_SUCCESS;
	uint16_t entries=0;
	if(!efi_provider_user_range(domain->mm,address,sizeof(entries),VM_READ)||
		mm_copy_from_user(domain->mm,&entries,address,sizeof(entries))||
		!entries||entries>EFI_WIFI_SUITE_LIMIT)return EFI_INVALID_PARAMETER;
	size_t bytes=list_offset+(size_t)entries*sizeof(*suites);
	if(!efi_provider_user_range(domain->mm,address,bytes,VM_READ)||
		mm_copy_from_user(domain->mm,suites,address+list_offset,(size_t)entries*sizeof(*suites)))
		return EFI_INVALID_PARAMETER;
	*count=entries;
	return EFI_SUCCESS;
}

static efi_status network_security(
	efi_domain*domain,const efi_80211_network*network,char*security,size_t size,uint8_t*ssid,size_t*ssid_len
){
	efi_80211_suite_selector akm[EFI_WIFI_SUITE_LIMIT],cipher[EFI_WIFI_SUITE_LIMIT];
	size_t akm_count=0,cipher_count=0;
	efi_status status;
	if(network->ssid.ssid_len>32||!network->ssid.ssid_len)return EFI_INVALID_PARAMETER;
	if((status=read_suite_list(
		domain,(uintn_t)network->akm_suite,offsetof(efi_80211_akm_suite_selector,akm_suite_list),akm,&akm_count
	))!=EFI_SUCCESS)return status;
	if((status=read_suite_list(
		domain,(uintn_t)network->cipher_suite,offsetof(efi_80211_cipher_suite_selector,cipher_suite_list),
		cipher,&cipher_count
	))!=EFI_SUCCESS)return status;
	memcpy(ssid,network->ssid.ssid,network->ssid.ssid_len);
	*ssid_len=network->ssid.ssid_len;
	if(!set_security(security,size,"open"))return EFI_UNSUPPORTED;
	if(!network->akm_suite)return EFI_SUCCESS;
	for(size_t i=0;i<akm_count;i++){
		if(akm[i].oui[0]||akm[i].oui[1]!=0x0f||akm[i].oui[2]!=0xac)continue;
		if(akm[i].suite_type==2||akm[i].suite_type==4)return set_security(security,size,"psk")?EFI_SUCCESS:EFI_UNSUPPORTED;
		if(akm[i].suite_type==6)return set_security(security,size,"psk-sha256")?EFI_SUCCESS:EFI_UNSUPPORTED;
		if(akm[i].suite_type==8||akm[i].suite_type==9)return set_security(security,size,"sae")?EFI_SUCCESS:EFI_UNSUPPORTED;
	}
	(void)cipher_count;
	return EFI_UNSUPPORTED;
}

efi_status efi_wifi_connect_network(efi_domain*domain,efi_wifi_state*state,efi_wifi_station*station,uintn_t token){
	efi_80211_connect_network_data data;
	uintn_t data_address=0,network_address=0;
	efi_80211_network network;
	efi_wifi_operation*operation=new_operation(domain,token,sizeof(efi_80211_connect_network_token));
	if(!operation)return EFI_INVALID_PARAMETER;
	if(mm_copy_from_user(
		domain->mm,&data_address,token+offsetof(efi_80211_connect_network_token,data),sizeof(data_address)
	)||!data_address||!efi_provider_user_range(domain->mm,data_address,sizeof(data),VM_READ)||
		mm_copy_from_user(domain->mm,&data,data_address,sizeof(data))||!data.network){
		drop_operation(domain,operation);
		return EFI_INVALID_PARAMETER;
	}
	network_address=(uintn_t)data.network;
	if(!efi_provider_user_range(domain->mm,network_address,sizeof(network),VM_READ)||
		mm_copy_from_user(domain->mm,&network,network_address,sizeof(network))){
		drop_operation(domain,operation);
		return EFI_INVALID_PARAMETER;
	}
	efi_status network_status=network_security(
		domain,&network,operation->security,sizeof(operation->security),operation->ssid,&operation->ssid_len
	);
	if(network_status!=EFI_SUCCESS){
		drop_operation(domain,operation);
		return network_status;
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
	operation->timeout_ms=!data.failure_timeout?EFI_WIFI_DEFAULT_CONNECT_TIMEOUT_MS:
		data.failure_timeout>=60?60000:data.failure_timeout*1000;
	return enqueue(domain,state,station,operation,EFI_WIFI_OPERATION_CONNECT);
}

efi_status efi_wifi_disconnect_network(efi_domain*domain,efi_wifi_state*state,efi_wifi_station*station,uintn_t token){
	efi_wifi_operation*operation=new_operation(domain,token,sizeof(efi_80211_disconnect_network_token));
	if(!operation)return EFI_INVALID_PARAMETER;
	return enqueue(domain,state,station,operation,EFI_WIFI_OPERATION_DISCONNECT);
}
