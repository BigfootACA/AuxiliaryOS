/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-wifi-test"
#include"../../uefi/execution/execution-private.h"
#include"../../uefi/domain/event-private.h"
#include"../../uefi/protocols/protocol-private.h"
#include"../../uefi/providers/call-private.h"
#include"../../uefi/providers/discovery.h"
#include"../../uefi/providers/provider-private.h"
#include"../../uefi/providers/wifi/wifi-private.h"
#include"../network/wireless-peer.h"
#include"../../network/wireless/core.h"
#include<kernel/tests/selftest.h>
#include<kernel/time/timer.h>
#include<kernel/crypt/hwrng.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/notifier.h>
#include<kernel/mm/pinned.h>
#include<kernel/ns/capable.h>
#include<kernel/task/task-api.h>
#include<efi/protocols/wifi2.h>
#include<efi/protocols/supplicant.h>
#include<efi/protocols/adapter_information.h>

#define SCRATCH_PAGES 16U
#define OFF_TOKEN 0U
#define OFF_NETWORK 0x100U
#define OFF_AKM 0x180U
#define OFF_DATA 0x200U

static unsigned passed,failed;
static efi_domain*domain;
static uintn_t scratch;
static uintn_t wifi_controller,wifi,supplicant,adapter;
static struct wireless_peer*efi_wifi_peer;
static const efi_guid borrowed_wifi_guid = {0x8237a005, 1, 2, {3}};
static const efi_guid backing_alias_wifi_guid = {0x8237a008, 1, 2, {3}};
static const efi_guid backing_cross_wifi_guid = {0x8237a009, 1, 2, {3}};
static const efi_guid parent_backing_wifi_guid = {0x8237a00b, 1, 2, {3}};
static const efi_guid stub_alias_wifi_guid = {0x8237a00c, 1, 2, {3}};
static const efi_guid child_alias_wifi_guid = {0x8237a00f, 1, 2, {3}};
static const efi_guid child_alias_wifi_guid2 = {0x8237a010, 1, 2, {3}};
static uintn_t borrowed_for_removal;
static uintn_t borrowed_for_removal_backing;
static uintn_t borrowed_for_removal_replacement;

static efi_domain**pause_discovery(size_t*count){
	efi_domain**domains=zalloc(256U*sizeof(*domains));
	if(!domains)return NULL;
	size_t used=0;
	uint64_t cursor=0,next=0;
	for(;;){
		efi_domain*page[32];
		size_t got=efi_domain_list_get(page,ARRAY_SIZE(page),cursor,&next);
		for(size_t i=0;i<got&&used<256U;i++)domains[used++]=page[i];
		if(!next||got<ARRAY_SIZE(page))break;
		cursor=next;
	}
	for(size_t i=0;i<used;i++){
		efi_provider_discovery_stop(domains[i]);
		efi_providers_clear(domains[i]);
	}
	*count=used;
	return domains;
}

static void resume_discovery(efi_domain**domains,size_t count){
	if(!domains)return;
	for(size_t i=0;i<count;i++){
		(void)efi_provider_discovery_start(domains[i]);
		efi_domain_unref(domains[i]);
	}
	free(domains);
}

static bool check(bool success,const char*description){
	if(success)passed++;
	else{
		failed++;
		log_error("FAIL: %s",description);
	}
	return success;
}

static efi_status invoke_protocol_stub(
	efi_domain*domain,uintn_t function,const uint64_t*args
){
	efi_provider_type type;
	unsigned method;
	bool background;
	efi_provider_instance*instance=efi_provider_stub_call_get(
		domain,function,&type,&method,&background
	);
	if(!instance)return EFI_UNSUPPORTED;
	efi_status status=instance->ops->invoke?
		instance->ops->invoke(domain,instance->state,method,args):EFI_UNSUPPORTED;
	efi_provider_stub_call_put(domain,instance,background);
	return status;
}

static void*at(unsigned offset){
	return (void*)mm_phys_to_virt(scratch+offset);
}

static bool signaled(uintn_t handle){
	efi_domain_event*pinned=NULL;
	if(efi_event_pin(domain,handle,&pinned))return false;
	spinlock_lock(&domain->event_lock);
	bool value=pinned->signaled;
	spinlock_unlock(&domain->event_lock);
	efi_event_release(domain,pinned);
	return value;
}

static void event_notify(efi_event event,void*context){
	(void)event;(void)context;
}

static uintn_t make_event(void){
	uintn_t handle=0;
	return efi_event_create(
		domain,EVT_NOTIFY_SIGNAL,TPL_CALLBACK,(uintn_t)event_notify,0,&handle
	)?0:handle;
}

static bool wait_token(volatile efi_status*status,uintn_t event){
	selftest_wait_while(*status==EFI_NOT_READY||!signaled(event)){
		task_yield();
	}
	return true;
}

static bool wait_event(uintn_t event){
	selftest_wait_while(!signaled(event)){
		task_yield();
	}
	return true;
}

static bool wait_idle(efi_wifi_state*state){
	selftest_wait_loop("EFI Wi-Fi provider reaches zero outstanding operations"){
		mutex_lock_uninterruptible(&state->lock);
		bool idle=state->operation_count==0;
		mutex_unlock(&state->lock);
		if(idle)return true;
		task_yield();
	}
}

static unsigned overlapping_notifiers(mm_struct*mm,uintn_t start,uintn_t end){
	unsigned count=0;
	spinlock_lock(&mm->lock);
	for(mm_notifier*notifier=mm->notifiers;notifier;notifier=notifier->next)
		if(notifier->start<end&&start<notifier->end)count++;
	spinlock_unlock(&mm->lock);
	return count;
}

static efi_status invoke(efi_wifi_method method,uint64_t*args){
	return efi_provider_invoke(domain,EFI_PROVIDER_WIFI,method,args);
}

static bool wait_wifi_protocols(void){
	{
		selftest_wait _do_wait=selftest_wait_begin("loop exit when ready",__FILE__,__LINE__);
		do{
			efi_protocol_view view;

			wifi_controller=wifi=supplicant=adapter=0;
			if(!efi_protocol_view_first(domain,&gEfiWiFi2ProtocolGuid,&view)&&view.interface){
				wifi_controller=view.handle;wifi=view.interface;
				bool ready=!efi_protocol_lookup(
					domain,wifi_controller,&gEfiSupplicantProtocolGuid,&supplicant
				)&&supplicant&&!efi_protocol_lookup(
					domain,wifi_controller,&gEfiAdapterInformationProtocolGuid,&adapter
				)&&adapter;
				if(ready)return true;
			}
			task_yield();
		}while(((true) && (selftest_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
	}
	return false;
}

static bool domain_has_wifi(efi_domain*runtime){
	efi_protocol_view view;
	return !efi_protocol_view_first(runtime,&gEfiWiFi2ProtocolGuid,&view)&&view.interface;
}

static bool wait_domain_wifi(efi_domain*runtime,uint64_t timeout_ms){
	uint64_t deadline=timer_read_milliseconds()+timeout_ms;
	do{
		if(domain_has_wifi(runtime))return true;
		task_msleep(10);
	}while(timer_read_milliseconds()<deadline);
	return domain_has_wifi(runtime);
}

/*
 * Earlier suites leave the default Runtime with live providers; its WiFi
 * discovery would race this suite for the station. Retire it: the next user
 * gets a fresh default Runtime.
 */
static bool retire_default_runtime(void){
	efi_domain*runtime=efi_domain_default_get();
	if(!runtime)return false;
	int r=efi_domain_destroy(runtime);
	efi_domain_unref(runtime);
	return !r||r==EALREADY;
}

static efi_domain*wifi_runtime(void){
	efi_domain*runtime=efi_domain_create(10,EFI_EXECUTION_EL0);
	if(runtime&&efi_execution_tables_create(runtime)){
		(void)efi_domain_destroy(runtime);
		efi_domain_unref(runtime);
		runtime=NULL;
	}
	return runtime;
}

static void drop_runtime(efi_domain**runtime,const char*what){
	if(!*runtime)return;
	check(!efi_domain_destroy(*runtime),what);
	efi_domain_unref(*runtime);
	*runtime=NULL;
}

/*
 * Two Runtimes and one station, the first one made to win: the second stays
 * quiet and exposes nothing, and takes the station when the owner releases it.
 */
static bool second_runtime_waits_for_owner(void){
	drop_runtime(&domain,"release the suite's Runtime before the two-Runtime case");
	efi_domain*first=wifi_runtime(),*second=NULL;
	bool ok=check(first&&wait_domain_wifi(first,5000),"the first Runtime claims the station");
	if(!ok)goto out;
	unsigned failures=efi_wifi_test_discovery_failures();
	second=wifi_runtime();
	if(!(ok=check(second!=NULL,"create a second WiFi Runtime")))goto out;
	/* Long past the second Runtime's discovery and its retries. */
	task_msleep(1000);
	ok=check(domain_has_wifi(first)&&!domain_has_wifi(second),"only the Runtime that owns the station exposes WiFi2");
	ok=check(efi_wifi_test_discovery_failures()==failures,"a station owned elsewhere is skipped, not a discovery failure")&&ok;
	drop_runtime(&first,"the owning Runtime releases the station");
	ok=check(wait_domain_wifi(second,5000),"the waiting Runtime takes the released station")&&ok;
out:
	drop_runtime(&first,"destroy the first WiFi Runtime");
	drop_runtime(&second,"destroy the second WiFi Runtime");
	return ok;
}

static efi_domain*failing_runtime;
static task*suite_task;
static completion claim_entered,claim_release;
static bool claim_held;

/* Every start of the failing Runtime fails right after its Claim; the first
 * one in its discovery worker holds the claim until released. A start in
 * this suite's own task (tables creation may discover inline) never waits. */
static int fail_after_claim(efi_domain*runtime){
	if(runtime!=failing_runtime)return 0;
	if(!claim_held&&task_current()!=suite_task){
		claim_held=true;
		complete(&claim_entered);
		while(wait_for_completion(&claim_release))task_yield();
	}
	return EIO;
}

/* An owner whose start fails after its Claim still hands the station over. */
static bool waiting_runtime_takes_over_failed_start(void){
	completion_init(&claim_entered,"efi-wifi-claim-entered");
	completion_init(&claim_release,"efi-wifi-claim-release");
	claim_held=false;
	suite_task=task_current();
	efi_wifi_test_claimed_hook(fail_after_claim);
	efi_domain*first=efi_domain_create(10,EFI_EXECUTION_EL0),*second=NULL;
	failing_runtime=first;
	bool ok=check(first&&!efi_execution_tables_create(first),"create a Runtime whose station start fails");
	if(ok)ok=check(!wait_for_completion_timeout(&claim_entered,5000),"the failing Runtime holds the Claim");
	if(!ok){complete(&claim_release);goto out;}
	second=wifi_runtime();
	if(!(ok=check(second!=NULL,"create a waiting Runtime"))){complete(&claim_release);goto out;}
	task_msleep(1000);
	ok=check(!domain_has_wifi(second),"the waiting Runtime leaves a claimed station alone");
	complete(&claim_release);
	ok=check(wait_domain_wifi(second,5000),"the waiting Runtime takes a station whose owner failed to start")&&ok;
	ok=check(!domain_has_wifi(first),"the failing Runtime exposes nothing")&&ok;
out:
	efi_wifi_test_claimed_hook(NULL);
	failing_runtime=NULL;
	drop_runtime(&first,"destroy the failing Runtime");
	drop_runtime(&second,"destroy the waiting Runtime");
	return ok;
}

static efi_domain*failing_pair[2];

static int both_fail_after_claim(efi_domain*runtime){
	return runtime==failing_pair[0]||runtime==failing_pair[1]?EIO:0;
}

/* Two Runtimes whose starts always fail stop at their retry budgets instead
 * of kicking each other forever. */
static bool failing_runtimes_settle(void){
	unsigned claims=efi_wifi_test_claims(),failures=efi_wifi_test_discovery_failures();
	efi_wifi_test_claimed_hook(both_fail_after_claim);
	bool ok=true;
	for(unsigned i=0;i<2;i++){
		failing_pair[i]=efi_domain_create(10,EFI_EXECUTION_EL0);
		ok=check(failing_pair[i]&&!efi_execution_tables_create(failing_pair[i]),"create a Runtime whose starts all fail")&&ok;
	}
	task_msleep(3000);
	unsigned settled=efi_wifi_test_claims();
	task_msleep(1000);
	unsigned later=efi_wifi_test_claims();
	unsigned warned=efi_wifi_test_discovery_failures()-failures;
	if(settled-claims>4*(EFI_WIFI_DISCOVERY_RETRIES+1)||later!=settled)
		log_error("efi-wifi: failing Runtimes claimed %u times, %u more after settling, %u failures",
			settled-claims,later-settled,warned);
	ok=check(settled-claims<=4*(EFI_WIFI_DISCOVERY_RETRIES+1)&&warned<=4*(EFI_WIFI_DISCOVERY_RETRIES+1),
		"failing Runtimes claim and warn a bounded number of times")&&ok;
	ok=check(later==settled,"failing Runtimes stop claiming once their budgets are spent")&&ok;
	efi_wifi_test_claimed_hook(NULL);
	for(unsigned i=0;i<2;i++)drop_runtime(&failing_pair[i],"destroy a failing Runtime");
	return ok;
}

static efi_status supplicant_data(efi_supplicant_data_type type,uint64_t data,uint64_t size){
	uint64_t args[4]={supplicant,type,data,size};
	return invoke(EFI_WIFI_SUPPLICANT_SET,args);
}

static bool set_credential(const char*password){
	uintn_t ssid=scratch+OFF_DATA+0x100;
	memcpy((void*)mm_phys_to_virt(ssid),"aux-hwsim",9);
	memcpy((void*)mm_phys_to_virt(scratch+OFF_DATA+0x120),password,strlen(password));
	if(supplicant_data(efi_supplicant_80211_target_ssid_name,ssid,9))return false;
	return supplicant_data(
		efi_supplicant_80211_psk_password,scratch+OFF_DATA+0x120,strlen(password)
	)==EFI_SUCCESS;
}

static bool supplicant_typed_sizes(void){
	static const struct{
		efi_supplicant_data_type type;
		size_t size;
	}typed[]={
		{efi_supplicant_80211_akm_suite,sizeof(efi_80211_suite_selector)},
		{efi_supplicant_80211_group_data_cipher_suite,sizeof(efi_80211_suite_selector)},
		{efi_supplicant_80211_pairwise_cipher_suite,sizeof(efi_80211_suite_selector)},
		{efi_supplicant_80211_station_mac,sizeof(efi_80211_mac_address)},
		{efi_supplicant_80211_target_ssid_mac,sizeof(efi_80211_mac_address)},
	};
	uintn_t data=scratch+OFF_DATA+0x200;
	for(size_t i=0;i<ARRAY_SIZE(typed);i++){
		if(supplicant_data(typed[i].type,data,typed[i].size-1)!=EFI_INVALID_PARAMETER||
			supplicant_data(typed[i].type,data,typed[i].size+1)!=EFI_INVALID_PARAMETER)return false;
	}
	efi_80211_suite_selector suite={{0x00,0x0f,0xac},2};
	efi_80211_mac_address address={{2,1,2,3,4,5}};
	memcpy((void*)mm_phys_to_virt(data),&suite,sizeof(suite));
	for(size_t i=0;i<ARRAY_SIZE(typed)-2;i++)
		if(supplicant_data(typed[i].type,data,sizeof(suite))!=EFI_UNSUPPORTED)return false;
	memcpy((void*)mm_phys_to_virt(data),&address,sizeof(address));
	if(supplicant_data(efi_supplicant_80211_station_mac,data,sizeof(address))!=EFI_UNSUPPORTED||
		supplicant_data(efi_supplicant_80211_target_ssid_mac,data,sizeof(address))!=EFI_SUCCESS)
		return false;
	efi_wifi_state*state=efi_provider_state(domain,EFI_PROVIDER_WIFI);
	efi_wifi_station*station=state&&state->stations?
		container_of(list_first(state->stations),efi_wifi_station,node):NULL;
	return station&&!memcmp(station->credential.bssid,address.addr,sizeof(address.addr));
}

static bool zero_length_information_elements_are_valid(void){
	static const uint8_t beginning[]={
		0,0,48,20,1,0,0,15,172,4,1,0,0,15,172,4,1,0,0,15,172,2,0,0,
	};
	static const uint8_t middle[]={
		1,1,0,0,0,48,20,1,0,0,15,172,4,1,0,0,15,172,4,1,0,0,15,172,2,0,0,
	};
	static const uint8_t end[]={
		48,20,1,0,0,15,172,4,1,0,0,15,172,4,1,0,0,15,172,2,0,0,0,0,
	};
	efi_wifi_scan_security security;
	return efi_wifi_parse_scan_ies(
		beginning,sizeof(beginning),&security
	)==EFI_WIFI_SCAN_IE_SUPPORTED&&
		security.akm_count==1&&security.akm[0]==2&&security.cipher_count==1&&security.cipher[0]==4&&
		efi_wifi_parse_scan_ies(middle,sizeof(middle),&security)==EFI_WIFI_SCAN_IE_SUPPORTED&&
		security.akm_count==1&&security.akm[0]==2&&security.cipher_count==1&&security.cipher[0]==4&&
		efi_wifi_parse_scan_ies(end,sizeof(end),&security)==EFI_WIFI_SCAN_IE_SUPPORTED&&
		security.akm_count==1&&security.akm[0]==2&&security.cipher_count==1&&security.cipher[0]==4;
}

static bool truncated_information_element_rejected(void){
	static const uint8_t truncated_rsn[]={0,0,48,20,1,0,0};
	static const uint8_t truncated_header[]={42};
	efi_wifi_scan_security security;
	return efi_wifi_parse_scan_ies(
		truncated_rsn,sizeof(truncated_rsn),&security
	)==EFI_WIFI_SCAN_IE_MALFORMED&&efi_wifi_parse_scan_ies(
		truncated_header,sizeof(truncated_header),&security
	)==EFI_WIFI_SCAN_IE_MALFORMED;
}

static bool oversized_rsn_counts_rejected(void){
	static const uint8_t ies[]={48,8,1,0,0,15,172,4,0xff,0xff};
	efi_wifi_scan_security security;
	return efi_wifi_parse_scan_ies(ies,sizeof(ies),&security)==EFI_WIFI_SCAN_IE_MALFORMED;
}

static bool unsupported_rsn_is_not_open(void){
	static const uint8_t ies[]={
		48,20,1,0,0,15,172,4,1,0,0,15,172,4,1,0,0,15,172,99,0,0,
	};
	efi_wifi_scan_security security;
	return efi_wifi_parse_scan_ies(ies,sizeof(ies),&security)==EFI_WIFI_SCAN_IE_UNSUPPORTED&&
		efi_wifi_parse_scan_ies(NULL,0,&security)==EFI_WIFI_SCAN_IE_OPEN;
}

static bool get_networks(bool secured){
	efi_80211_get_networks_token*token=at(OFF_TOKEN);
	uintn_t token_event=make_event();
	if(!token_event){
		log_error("create scan token event failed");
		return false;
	}
	memzero(token,sizeof(*token));
	token->event=(efi_event)token_event;
	token->status=EFI_NOT_READY;
	uint64_t args[2]={wifi,scratch+OFF_TOKEN};
	efi_status start=invoke(EFI_WIFI_GET_NETWORKS,args);
	if(start){
		log_error("GetNetworks start failed: 0x%llx",(unsigned long long)start);
		return false;
	}
	if(!wait_token(&token->status,token_event)||token->status!=EFI_SUCCESS||!token->result){
		log_error("scan token status 0x%llx result %p",(unsigned long long)token->status,token->result);
		return false;
	}
	efi_80211_get_networks_result*result=(void*)mm_phys_to_virt((uintn_t)token->result);
	bool found=false;
	for(unsigned i=0;i<result->num_of_network_desc;i++){
		efi_80211_network*network=&result->network_desc[i].network;
		if(network->ssid.ssid_len!=9||memcmp(network->ssid.ssid,"aux-hwsim",9))continue;
		if(!secured){
			found=!network->akm_suite&&!network->cipher_suite;
			break;
		}
		uintn_t akm_address=(uintn_t)network->akm_suite;
		uintn_t cipher_address=(uintn_t)network->cipher_suite;
		if(!akm_address||!cipher_address)break;
		efi_80211_akm_suite_selector*akm=(void*)mm_phys_to_virt(akm_address);
		efi_80211_cipher_suite_selector*cipher=(void*)mm_phys_to_virt(cipher_address);
		found=akm->akm_suite_count&&akm->akm_suite_list[0].suite_type==2&&
			cipher->cipher_suite_count&&cipher->cipher_suite_list[0].suite_type==4;
		break;
	}
	found=found&&signaled(token_event);
	efi_status freed=efi_domain_free_pool(domain,(uintn_t)token->result);
	efi_status freed_again=efi_domain_free_pool(domain,(uintn_t)token->result);
	token->result=NULL;
	return found&&freed==EFI_SUCCESS&&freed_again!=EFI_SUCCESS;
}

static bool privilege_checks_fail_closed(void){
	task*owner=task_current();
	if(!owner)return false;
	uint64_t capabilities=owner->cap_effective;
	owner->cap_effective&=~(1ULL<<NS_CAP_NET_ADMIN);
	uint64_t args[4]={wifi,0,0,0};
	bool denied=invoke(EFI_WIFI_GET_NETWORKS,args)==EFI_ACCESS_DENIED;
	denied&=invoke(EFI_WIFI_CONNECT_NETWORK,args)==EFI_ACCESS_DENIED;
	denied&=invoke(EFI_WIFI_DISCONNECT_NETWORK,args)==EFI_ACCESS_DENIED;
	args[0]=supplicant;
	args[1]=efi_supplicant_80211_psk_password;
	denied&=invoke(EFI_WIFI_SUPPLICANT_SET,args)==EFI_ACCESS_DENIED;
	owner->cap_effective=capabilities;
	return denied;
}

static bool pae_state_unsupported(void){
	uintn_t*size=(void*)at(OFF_DATA+0x80);
	uint8_t*data=at(OFF_DATA+0x40);
	uint64_t args[4]={supplicant,efi_supplicant_state,scratch+OFF_DATA+0x40,scratch+OFF_DATA+0x80};
	*size=sizeof(*data);
	bool small=invoke(EFI_WIFI_SUPPLICANT_GET,args)==EFI_UNSUPPORTED&&*size==sizeof(*data);
	*size=256;
	bool large=invoke(EFI_WIFI_SUPPLICANT_GET,args)==EFI_UNSUPPORTED&&*size==256;
	return small&&large;
}

static bool link_state_size_write_rejected(void){
	uintn_t readonly=0,size=sizeof(uint8_t);
	if(efi_domain_allocate_owned(domain,efi_bs_data,1,VM_READ,&readonly)!=EFI_SUCCESS)return false;
	memcpy((void*)mm_phys_to_virt(readonly),&size,sizeof(size));
	uint64_t args[4]={supplicant,efi_supplicant_80211_link_state,scratch+OFF_DATA+0x40,readonly};
	efi_status status=invoke(EFI_WIFI_SUPPLICANT_GET,args);
	efi_status freed=efi_domain_free_owned(domain,readonly,1);
	return status==EFI_INVALID_PARAMETER&&freed==EFI_SUCCESS;
}

static bool truncated_scan_token_rejected(void){
	efi_wifi_state*state=efi_provider_state(domain,EFI_PROVIDER_WIFI);
	uintn_t page=scratch+PAGE_SIZE;
	uintn_t token_address=page-sizeof(uintn_t);
	uintn_t event=make_event();
	if(!state||!event||mm_unmap_area(domain->mm,page,PAGE_SIZE))return false;
	*(efi_event*)mm_phys_to_virt(token_address)=(efi_event)event;
	uint64_t args[2]={wifi,token_address};
	efi_status status=invoke(EFI_WIFI_GET_NETWORKS,args);
	if(status==EFI_SUCCESS){
		(void)wait_event(event);
		(void)wait_idle(state);
	}
	(void)efi_event_close(domain,event);
	int remap=mm_map_pinned(
		domain->mm,page,domain->memory,page-mm_pinned_phys(domain->memory),PAGE_SIZE,VM_READ|VM_WRITE
	);
	return status==EFI_INVALID_PARAMETER&&!remap;
}

static bool misaligned_scan_token_rejected(void){
	uint64_t args[2]={wifi,scratch+OFF_TOKEN+1};
	return invoke(EFI_WIFI_GET_NETWORKS,args)==EFI_INVALID_PARAMETER;
}

static unsigned variable_ranges_rejected(void){
	efi_wifi_state*state=efi_provider_state(domain,EFI_PROVIDER_WIFI);
	efi_wifi_station*station=state&&state->stations?
		container_of(list_first(state->stations),efi_wifi_station,node):NULL;
	uintn_t page=scratch+PAGE_SIZE;
	if(!state||!station||mm_unmap_area(domain->mm,page,PAGE_SIZE))return 0;
	uint16_t count=1;
	memcpy((void*)mm_phys_to_virt(page-sizeof(count)),&count,sizeof(count));
	efi_80211_network*network=at(OFF_NETWORK);
	efi_80211_connect_network_data*data=at(OFF_DATA);
	efi_80211_connect_network_token*token=at(OFF_TOKEN);
	memzero(network,sizeof(*network));
	network->bss_type=ieee_infrastructure_bss;
	network->ssid.ssid_len=9;
	memcpy(network->ssid.ssid,"aux-hwsim",9);
	network->akm_suite=(void*)(page-sizeof(count));
	memzero(data,sizeof(*data));
	data->network=(void*)(scratch+OFF_NETWORK);
	memzero(token,sizeof(*token));
	token->data=(void*)(scratch+OFF_DATA);
	uint64_t args[2]={wifi,scratch+OFF_TOKEN};
	efi_status akm=invoke(EFI_WIFI_CONNECT_NETWORK,args);
	bool akm_rejected=akm==EFI_INVALID_PARAMETER;

	memzero(network,sizeof(*network));
	network->bss_type=ieee_infrastructure_bss;
	network->ssid.ssid_len=9;
	memcpy(network->ssid.ssid,"aux-hwsim",9);
	network->cipher_suite=(void*)(page-sizeof(count));
	data->network=(void*)(scratch+OFF_NETWORK);
	token->data=(void*)(scratch+OFF_DATA);
	mutex_lock_uninterruptible(&state->lock);
	station->busy=true;
	mutex_unlock(&state->lock);
	efi_status cipher=invoke(EFI_WIFI_CONNECT_NETWORK,args);
	mutex_lock_uninterruptible(&state->lock);
	station->busy=false;
	mutex_unlock(&state->lock);
	bool cipher_rejected=cipher==EFI_INVALID_PARAMETER;

	uint32_t hidden_count=1;
	efi_80211_get_networks_data*hidden=(void*)(page-sizeof(hidden_count));
	memcpy((void*)mm_phys_to_virt(page-sizeof(hidden_count)),&hidden_count,sizeof(hidden_count));
	efi_80211_get_networks_token*scan_token=at(OFF_TOKEN);
	memzero(scan_token,sizeof(*scan_token));
	scan_token->data=hidden;
	args[1]=scratch+OFF_TOKEN;
	efi_status ssid_list=invoke(EFI_WIFI_GET_NETWORKS,args);
	bool hidden_rejected=ssid_list==EFI_INVALID_PARAMETER;
	int remap=mm_map_pinned(
		domain->mm,page,domain->memory,page-mm_pinned_phys(domain->memory),PAGE_SIZE,VM_READ|VM_WRITE
	);
	return (akm_rejected?1U:0U)|(cipher_rejected?2U:0U)|(hidden_rejected&&!remap?4U:0U);
}

typedef enum wifi_cancel_reason{
	WIFI_CANCEL_EVENT,
	WIFI_CANCEL_IMAGE,
	WIFI_CANCEL_STATION,
	WIFI_CANCEL_BUFFER,
}wifi_cancel_reason;

static void hold_wifi_operation_finish(void*data){
	bool*release=data;
	while(!__atomic_load_n(release,__ATOMIC_ACQUIRE))task_yield();
}

static bool cancelled_scan_releases_resources(wifi_cancel_reason reason){
	efi_wifi_state*state=efi_provider_state(domain,EFI_PROVIDER_WIFI);
	if(!state||!wait_idle(state))return false;
	mutex_lock_uninterruptible(&state->lock);
	efi_wifi_station*station=state->stations?
		container_of(list_first(state->stations),efi_wifi_station,node):NULL;
	unsigned refs=station?station->refs:0;
	mutex_unlock(&state->lock);
	if(!station)return false;
	efi_80211_get_networks_token*token=at(OFF_TOKEN);
	uintn_t event=make_event(),page=round_down(scratch+OFF_TOKEN,PAGE_SIZE);
	if(!event)return false;
	memzero(token,sizeof(*token));
	token->event=(efi_event)event;
	token->status=EFI_NOT_READY;
	efi_domain_event*monitor=NULL;
	if(efi_event_pin(domain,event,&monitor)!=EFI_SUCCESS){
		(void)efi_event_close(domain,event);
		return false;
	}
	unsigned pins=overlapping_notifiers(domain->mm,page,page+PAGE_SIZE);
	uint64_t args[2]={wifi,scratch+OFF_TOKEN};
	bool release=false;
	efi_wifi_test_set_finish_hook(hold_wifi_operation_finish,&release);
	efi_status start=invoke(EFI_WIFI_GET_NETWORKS,args);
	if(start){
		efi_wifi_test_set_finish_hook(NULL,NULL);
		(void)efi_event_close(domain,event);
		efi_event_release(domain,monitor);
		return false;
	}
	bool image_marked=false,station_removed=false,unmapped=false;
	bool event_closed=false,scan_safe=false;
	efi_status closed=EFI_SUCCESS;
	efi_image_record image={.domain=domain,.state=EFI_IMAGE_DEAD};
	switch(reason){
	case WIFI_CANCEL_EVENT:
		closed=efi_event_close(domain,event);
		event_closed=closed==EFI_SUCCESS;
		break;
	case WIFI_CANCEL_IMAGE:
		spinlock_lock(&domain->event_lock);
		monitor->image_record=&image;
		spinlock_unlock(&domain->event_lock);
		image_marked=true;
		scan_safe=efi_dispatcher_ensure(domain)==0;
		efi_wifi_image_remove(domain,state,&image);
		break;
	case WIFI_CANCEL_STATION:
		efi_wifi_cancel_station(state,station);
		station_removed=true;
		break;
	case WIFI_CANCEL_BUFFER:
		unmapped=!mm_unmap_area(domain->mm,page,PAGE_SIZE);
		break;
	}
	__atomic_store_n(&release,true,__ATOMIC_RELEASE);
	bool idle=wait_idle(state);
	efi_wifi_test_set_finish_hook(NULL,NULL);
	if(image_marked){
		spinlock_lock(&domain->event_lock);
		monitor->image_record=NULL;
		spinlock_unlock(&domain->event_lock);
	}
	if(station_removed){
		mutex_lock_uninterruptible(&state->lock);
		__atomic_store_n(&station->removed,false,__ATOMIC_RELEASE);
		mutex_unlock(&state->lock);
	}
	if(!event_closed)closed=efi_event_close(domain,event);
	spinlock_lock(&domain->event_lock);
	bool released=monitor->refs==1&&monitor->closed;
	bool completion_signaled=monitor->signaled;
	spinlock_unlock(&domain->event_lock);
	efi_event_release(domain,monitor);
	mutex_lock_uninterruptible(&state->lock);
	bool unlinked=state->operation_count==0&&station->refs==refs;
	mutex_unlock(&state->lock);
	int remap=unmapped?mm_map_pinned(
		domain->mm,page,domain->memory,page-mm_pinned_phys(domain->memory),PAGE_SIZE,VM_READ|VM_WRITE
	):0;
	bool status=false;
	if(reason!=WIFI_CANCEL_BUFFER)status=token->status==EFI_ABORTED;
	else if(!unmapped||!remap)status=token->status==EFI_NOT_READY;
	return closed==EFI_SUCCESS&&idle&&released&&unlinked&&status&&
		(reason!=WIFI_CANCEL_IMAGE||scan_safe)&&
		(reason!=WIFI_CANCEL_BUFFER||!completion_signaled)&&
		overlapping_notifiers(domain->mm,page,page+PAGE_SIZE)==pins&&!remap&&
		(reason!=WIFI_CANCEL_BUFFER||unmapped);
}

static bool secret_scrubbing(void){
	efi_wifi_operation operation;
	efi_wifi_station station;
	memset(&operation,0xa5,sizeof(operation));
	memset(&station,0xa5,sizeof(station));
	efi_wifi_operation_scrub(&operation);
	efi_wifi_credential_clear(&station);
	const uint8_t*operation_bytes=(const uint8_t*)&operation;
	const uint8_t*credential_bytes=(const uint8_t*)&station.credential;
	for(size_t i=0;i<sizeof(operation);i++)if(operation_bytes[i])return false;
	for(size_t i=0;i<sizeof(station.credential);i++)if(credential_bytes[i])return false;
	return true;
}

static void add_test_operation(efi_wifi_state*state,efi_wifi_operation*operation){
	mutex_lock_uninterruptible(&state->lock);
	list_obj_add(&state->operations,&operation->node);
	state->operation_count++;
	mutex_unlock(&state->lock);
}

static void remove_test_operation(efi_wifi_state*state,efi_wifi_operation*operation){
	mutex_lock_uninterruptible(&state->lock);
	list_obj_strip(&state->operations,&operation->node);
	state->operation_count--;
	mutex_unlock(&state->lock);
}

static bool cancellation_contracts(void){
	efi_wifi_state*state=efi_provider_state(domain,EFI_PROVIDER_WIFI);
	if(!state)return false;
	efi_wifi_station test_station={.state=state};
	mm_user_pages*pages=mm_user_pages_pin(domain->mm,scratch,PAGE_SIZE,MM_PIN_READ|MM_PIN_WRITE);
	if(!pages)return false;

	efi_wifi_operation operation={.station=&test_station,.token_pages=pages};
	uintn_t event=make_event();
	if(!event||efi_event_pin(domain,event,&operation.event)!=EFI_SUCCESS){
		mm_user_pages_unref(pages);
		if(event)(void)efi_event_close(domain,event);
		return false;
	}
	operation.has_event=true;
	bool event_closed=efi_event_close(domain,event)==EFI_SUCCESS&&efi_wifi_operation_cancelled(&operation);
	efi_event_release(domain,operation.event);
	operation.event=NULL;
	operation.has_event=false;
	mm_user_pages_unref(pages);

	pages=mm_user_pages_pin(domain->mm,scratch,PAGE_SIZE,MM_PIN_READ|MM_PIN_WRITE);
	if(!pages)return false;
	efi_wifi_station removed_station={.state=state};
	operation=(efi_wifi_operation){.station=&removed_station,.token_pages=pages};
	add_test_operation(state,&operation);
	efi_wifi_cancel_station(state,&removed_station);
	bool nic_removed=__atomic_load_n(&operation.cancelled,__ATOMIC_ACQUIRE)&&
		efi_wifi_operation_cancelled(&operation);
	remove_test_operation(state,&operation);
	mm_user_pages_unref(pages);

	pages=mm_user_pages_pin(domain->mm,scratch,PAGE_SIZE,MM_PIN_READ|MM_PIN_WRITE);
	if(!pages)return false;
	event=make_event();
	if(!event||efi_event_pin(domain,event,&operation.event)!=EFI_SUCCESS){
		mm_user_pages_unref(pages);
		if(event)(void)efi_event_close(domain,event);
		return false;
	}
	operation=(efi_wifi_operation){.station=&test_station,.event=operation.event,.has_event=true,.token_pages=pages};
	efi_image_record image={.domain=domain,.state=EFI_IMAGE_DEAD};
	spinlock_lock(&domain->event_lock);
	operation.event->image_record=&image;
	spinlock_unlock(&domain->event_lock);
	bool scan_safe=efi_dispatcher_ensure(domain)==0;
	add_test_operation(state,&operation);
	efi_wifi_image_remove(domain,state,&image);
	bool image_removed=__atomic_load_n(&operation.cancelled,__ATOMIC_ACQUIRE);
	remove_test_operation(state,&operation);
	spinlock_lock(&domain->event_lock);
	operation.event->image_record=NULL;
	spinlock_unlock(&domain->event_lock);
	efi_event_release(domain,operation.event);
	(void)efi_event_close(domain,event);
	mm_user_pages_unref(pages);

	pages=mm_user_pages_pin(domain->mm,scratch,2*PAGE_SIZE,MM_PIN_READ|MM_PIN_WRITE);
	if(!pages)return false;
	operation=(efi_wifi_operation){.station=&test_station,.token_pages=pages};
	uintn_t unmap=scratch+PAGE_SIZE;
	bool unmapped=!mm_unmap_area(domain->mm,unmap,PAGE_SIZE);
	bool buffer_unmapped=unmapped&&!mm_user_pages_valid(pages)&&efi_wifi_operation_cancelled(&operation);
	mm_user_pages_unref(pages);
	int remap=unmapped?mm_map_pinned(
		domain->mm,unmap,domain->memory,unmap-mm_pinned_phys(domain->memory),PAGE_SIZE,VM_READ|VM_WRITE
	):EINVAL;
	return event_closed&&nic_removed&&image_removed&&scan_safe&&buffer_unmapped&&!remap;
}

static bool disconnect_network(void){
	efi_80211_disconnect_network_token*token=at(OFF_TOKEN);
	uintn_t token_event=make_event();
	if(!token_event)return false;
	memzero(token,sizeof(*token));
	token->event=(efi_event)token_event;
	token->status=EFI_NOT_READY;
	uint64_t args[2]={wifi,scratch+OFF_TOKEN};
	efi_status start=invoke(EFI_WIFI_DISCONNECT_NETWORK,args);
	if(start||!wait_token(&token->status,token_event)||token->status!=EFI_SUCCESS){
		log_error(
			"disconnect start 0x%llx status 0x%llx event %d",
			(unsigned long long)start,(unsigned long long)token->status,signaled(token_event)
		);
		return false;
	}
	return true;
}

static bool link_is(efi_80211_link_state wanted){
	uint8_t value=0;
	uintn_t size=sizeof(value);
	uint64_t args[4]={supplicant,efi_supplicant_80211_link_state,scratch+OFF_DATA+0x40,scratch+OFF_DATA+0x80};
	*(uintn_t*)((uint8_t*)at(OFF_DATA)+0x80)=size;
	if(invoke(EFI_WIFI_SUPPLICANT_GET,args)||*(uintn_t*)at(OFF_DATA+0x80)!=sizeof(value))
		return false;
	value=*(uint8_t*)at(OFF_DATA+0x40);
	return value==wanted;
}

static bool media_state(efi_status expected){
	efi_guid type=gEfiAdapterInfoMediaStateGuid;
	memcpy(at(OFF_DATA+0xc0),&type,sizeof(type));
	uint64_t args[4]={adapter,scratch+OFF_DATA+0xc0,scratch+OFF_DATA+0xd0,scratch+OFF_DATA+0xd8};
	if(invoke(EFI_WIFI_ADAPTER_GET,args))return false;
	uintn_t block=*(uintn_t*)at(OFF_DATA+0xd0);
	uintn_t size=*(uintn_t*)at(OFF_DATA+0xd8);
	efi_adapter_info_media_state*state=(void*)mm_phys_to_virt(block);
	bool match=size==sizeof(*state)&&state->media_state==expected;
	efi_status freed=efi_domain_free_pool(domain,block);
	return match&&freed==EFI_SUCCESS;
}

static bool media_type(void){
	efi_guid type=gEfiAdapterInfoMediaTypeGuid;
	memcpy(at(OFF_DATA+0xc0),&type,sizeof(type));
	uint64_t args[4]={adapter,scratch+OFF_DATA+0xc0,scratch+OFF_DATA+0xd0,scratch+OFF_DATA+0xd8};
	if(invoke(EFI_WIFI_ADAPTER_GET,args))return false;
	uintn_t block=*(uintn_t*)at(OFF_DATA+0xd0);
	uintn_t size=*(uintn_t*)at(OFF_DATA+0xd8);
	efi_adapter_info_media_type*media=(void*)mm_phys_to_virt(block);
	bool match=size==sizeof(*media)&&media->media_type==EFI_WIFI_MEDIA_TYPE_WIRELESS;
	efi_status freed=efi_domain_free_pool(domain,block);
	return match&&freed==EFI_SUCCESS;
}

static bool supplicant_lists(void){
	efi_80211_suite_selector suites[8];
	uintn_t size=sizeof(suites);
	memzero(suites,sizeof(suites));
	*(uintn_t*)at(OFF_DATA+0x340)=size;
	uint64_t args[4]={supplicant,efi_supplicant_80211_supported_akm_suites,
		scratch+OFF_DATA+0x300,scratch+OFF_DATA+0x340};
	if(invoke(EFI_WIFI_SUPPLICANT_GET,args))return false;
	size=*(uintn_t*)at(OFF_DATA+0x340);
	if(size!=4*sizeof(efi_80211_suite_selector))return false;
	memcpy(suites,at(OFF_DATA+0x300),size);
	return suites[0].suite_type==2&&suites[3].suite_type==9;
}

static bool supplicant_binding(void){
	uintn_t binding=0,child=0;
	if(efi_protocol_lookup(
		domain,wifi_controller,&gEfiSupplicantServiceBindingProtocolGuid,&binding
	)||!binding)return false;
	uint64_t args[2]={binding,scratch+OFF_DATA+0x400};
	*(uintn_t *)at(OFF_DATA + 0x400) = 0;
	if(invoke(EFI_WIFI_SUPPLICANT_CREATE_CHILD,args))return false;
	child=*(uintn_t*)at(OFF_DATA+0x400);
	uintn_t interface=0;
	efi_status status=efi_protocol_lookup(domain,child,&gEfiSupplicantProtocolGuid,&interface);
	args[0]=binding;
	args[1]=child;
	if(invoke(EFI_WIFI_SUPPLICANT_DESTROY_CHILD,args))return false;
	return status==EFI_SUCCESS&&interface&&child!=wifi;
}

static bool supplicant_destroy_child_statuses(void){
	efi_wifi_state*state=efi_provider_state(domain,EFI_PROVIDER_WIFI);
	efi_wifi_station*station=state&&state->stations?
		container_of(list_first(state->stations),efi_wifi_station,node):NULL;
	return station&&efi_wifi_destroy_child(domain,station,0)==EFI_INVALID_PARAMETER&&
		efi_wifi_destroy_child(domain,station,wifi_controller)==EFI_UNSUPPORTED;
}

static bool supplicant_borrowed_child(void)
{
	uintn_t binding = 0, borrowed = 0, actual = 0, interface = 0;
	efi_protocol_binding other = {borrowed_wifi_guid, scratch};
	bool success = false;

	if (efi_protocol_lookup(domain, wifi_controller,
		&gEfiSupplicantServiceBindingProtocolGuid, &binding) ||
		efi_protocol_install_many(domain, &borrowed, &other, 1, true, false, NULL, NULL))
		return false;
	*(uintn_t *)at(OFF_DATA + 0x400) = borrowed;
	uint64_t args[2] = {binding, scratch + OFF_DATA + 0x400};

	if (invoke(EFI_WIFI_SUPPLICANT_CREATE_CHILD, args) == EFI_SUCCESS) {
		actual = *(uintn_t *)at(OFF_DATA + 0x400);
		success = actual == borrowed &&
			efi_protocol_lookup(domain, actual, &gEfiSupplicantProtocolGuid,
					    &interface) == EFI_SUCCESS;
		args[1] = actual;
		if (invoke(EFI_WIFI_SUPPLICANT_DESTROY_CHILD, args) != EFI_SUCCESS)
			success = false;
	}
	if (efi_protocol_lookup(domain, borrowed, &borrowed_wifi_guid, &interface) ||
		interface != scratch)
		success = false;
	efi_protocol_remove_handle(domain, borrowed);
	return success;
}

static uintn_t supplicant_borrowed_for_removal(void)
{
	uintn_t binding = 0, borrowed = 0;
	efi_protocol_binding other = {borrowed_wifi_guid, scratch};

	if (efi_protocol_lookup(domain, wifi_controller,
		&gEfiSupplicantServiceBindingProtocolGuid, &binding) ||
		efi_protocol_install_many(domain, &borrowed, &other, 1, true, false, NULL, NULL))
		return 0;
	*(uintn_t *)at(OFF_DATA + 0x400) = borrowed;
	uint64_t args[2] = {binding, scratch + OFF_DATA + 0x400};

	if (invoke(EFI_WIFI_SUPPLICANT_CREATE_CHILD, args) != EFI_SUCCESS ||
		*(uintn_t *)at(OFF_DATA + 0x400) != borrowed) {
		efi_protocol_remove_handle(domain, borrowed);
		return 0;
	}
	efi_wifi_state*state=efi_provider_state(domain,EFI_PROVIDER_WIFI);
	efi_wifi_station*station=state&&state->stations?
		container_of(list_first(state->stations),efi_wifi_station,node):NULL;
	efi_wifi_child*child=NULL;
	if(station){
		mutex_lock_uninterruptible(&state->lock);
		for(list*l=list_first(station->children);l;l=list_next(l)){
			container_val(candidate,l,efi_wifi_child,node);
			if(candidate->handle==borrowed){child=candidate;break;}
		}
		mutex_unlock(&state->lock);
	}
	uintn_t replacement=child?child->supplicant+8:0;
	if(!child||!replacement||efi_protocol_modify(
		domain,borrowed,&gEfiSupplicantProtocolGuid,child->supplicant,replacement,false
	)!=EFI_SUCCESS){
		args[1]=borrowed;
		(void)invoke(EFI_WIFI_SUPPLICANT_DESTROY_CHILD,args);
		efi_protocol_remove_handle(domain, borrowed);
		return 0;
	}
	borrowed_for_removal_backing=child->backing;
	borrowed_for_removal_replacement=replacement;
	return borrowed;
}

typedef struct wifi_child_race{
	efi_domain*domain;
	efi_wifi_state*state;
	uintn_t binding;
	uintn_t output;
	volatile bool first_created;
	volatile bool removal_started;
	volatile bool removed;
	volatile bool worker_done;
	uintn_t child;
	unsigned creates;
	unsigned destroys;
	int worker_error;
}wifi_child_race;

static int wifi_child_race_worker(void*data){
	wifi_child_race*race=data;
	for(unsigned i=0;i<64;i++){
		uint64_t args[2]={race->binding,race->output};
		*(uintn_t *)mm_phys_to_virt(race->output) = 0;
		efi_status status=invoke(EFI_WIFI_SUPPLICANT_CREATE_CHILD,args);
		if(status!=EFI_SUCCESS){
			if(race->first_created&&(status==EFI_INVALID_PARAMETER||status==EFI_ABORTED))break;
			race->worker_error=(int)status;
			break;
		}
		uintn_t child=*(uintn_t*)mm_phys_to_virt(race->output);
		if(!child){
			race->worker_error=EIO;
			break;
		}
		race->child=child;
		race->creates++;
		if(!i){
			__atomic_store_n(&race->first_created,true,__ATOMIC_RELEASE);
			while(!__atomic_load_n(&race->removal_started,__ATOMIC_ACQUIRE))task_yield();
			log_debug("child race: teardown started for child %llx",(unsigned long long)child);
		}
		task_yield();
		args[1]=child;
		status=invoke(EFI_WIFI_SUPPLICANT_DESTROY_CHILD,args);
		if(!i)log_debug("child race: DestroyChild returned 0x%llx",(unsigned long long)status);
		if(status==EFI_SUCCESS)race->destroys++;
		else if(status==EFI_INVALID_PARAMETER||status==EFI_NOT_FOUND||status==EFI_ABORTED)break;
		else{
			race->worker_error=(int)status;
			break;
		}
		task_yield();
	}
	__atomic_store_n(&race->worker_done,true,__ATOMIC_RELEASE);
	return race->worker_error?EIO:0;
}

static int wifi_station_remove_worker(void*data){
	wifi_child_race*race=data;
	while(!__atomic_load_n(&race->first_created,__ATOMIC_ACQUIRE)&&
		!__atomic_load_n(&race->worker_done,__ATOMIC_ACQUIRE))task_yield();
	if(!__atomic_load_n(&race->first_created,__ATOMIC_ACQUIRE))return EIO;
	__atomic_store_n(&race->removal_started,true,__ATOMIC_RELEASE);
	log_debug("child race: quiesce starting");
	efi_wifi_quiesce(race->domain,race->state);
	log_debug("child race: quiesce complete");
	efi_wifi_destroy_stations(race->domain,race->state);
	log_debug("child race: stations removed");
	__atomic_store_n(&race->removed,true,__ATOMIC_RELEASE);
	return 0;
}

static bool child_removal_race(void){
	efi_wifi_state*state=efi_provider_state(domain,EFI_PROVIDER_WIFI);
	uintn_t binding=0;
	if(!state)return false;
	if(efi_protocol_lookup(
		domain,wifi,&gEfiSupplicantServiceBindingProtocolGuid,&binding
	)||!binding)return false;
	wifi_child_race race={
		.domain=domain,.state=state,.binding=binding,.output=scratch+OFF_DATA+0x400,
	};
	task*remover=task_create_kernel_ex(
		"efi-wifi-remove",wifi_station_remove_worker,&race,TASK_PRIORITY_DEFAULT,false
	);
	task*worker=task_create_kernel_ex(
		"efi-wifi-child-race",wifi_child_race_worker,&race,TASK_PRIORITY_DEFAULT,false
	);
	if(!remover||!worker){
		if(remover)task_free(remover);
		if(worker)task_free(worker);
		return false;
	}
	if(task_start(remover)){
		task_free(remover);
		task_free(worker);
		return false;
	}
	if(task_start(worker)){
		task_free(worker);
		__atomic_store_n(&race.worker_done,true,__ATOMIC_RELEASE);
		int code=0;
		(void)task_join(remover,&code);
		return false;
	}
	int worker_code=0,remover_code=0;
	int worker_join=task_join(worker,&worker_code);
	int remover_join=task_join(remover,&remover_code);
	uintn_t handles[1];
	uintn_t child_interface=0;
	size_t supplicant_count=efi_protocol_handles(
		domain,&gEfiSupplicantProtocolGuid,handles,ARRAY_SIZE(handles)
	);
	size_t binding_count=efi_protocol_handles(
		domain,&gEfiSupplicantServiceBindingProtocolGuid,handles,ARRAY_SIZE(handles)
	);
	efi_status child_status=efi_protocol_lookup(
		domain,race.child,&gEfiSupplicantProtocolGuid,&child_interface
	);
	uintn_t retained_interface=0;
	efi_status retained_lookup=efi_protocol_lookup(
		domain,borrowed_for_removal,&gEfiSupplicantProtocolGuid,&retained_interface
	);
	efi_status retained_backing=efi_domain_protect_owned(
		domain,borrowed_for_removal_backing,1,efi_bs_data,VM_READ|VM_WRITE
	);
	bool gone=!binding_count&&child_status==EFI_INVALID_PARAMETER&&
		((borrowed_for_removal_backing&&supplicant_count==1&&
			retained_lookup==EFI_SUCCESS&&retained_interface==borrowed_for_removal_replacement&&
			retained_backing==EFI_SUCCESS)||
		(!borrowed_for_removal_backing&&!supplicant_count));
	bool success=!worker_join&&!remover_join&&!worker_code&&!remover_code&&race.removed&&
		race.creates>=1&&race.creates>=race.destroys&&race.creates-race.destroys<=1&&
		!race.worker_error&&gone;
	if(!success)log_error(
		"child removal race: joins %d/%d codes %d/%d counts %u/%u "
		"error %d removed %u protocols %zu/%zu lookup 0x%llx",
		worker_join,remover_join,worker_code,remover_code,race.creates,race.destroys,race.worker_error,
		race.removed,supplicant_count,binding_count,(unsigned long long)child_status
	);
	return success;
}

typedef struct wifi_child_method_race{
	efi_wifi_child*child_object;
	uintn_t interface;
	bool entered;
	bool release;
	uintn_t observed_backing;
	efi_status status;
}wifi_child_method_race;

static void block_wifi_child_method(void*data){
	wifi_child_method_race*race=data;
	__atomic_store_n(&race->entered,true,__ATOMIC_RELEASE);
	while(!__atomic_load_n(&race->release,__ATOMIC_ACQUIRE))task_yield();
	race->observed_backing=race->child_object->backing;
}

static int wifi_child_method_worker(void*data){
	wifi_child_method_race*race=data;
	uintn_t size=64;
	memcpy((void*)mm_phys_to_virt(scratch+OFF_DATA+0x340),&size,sizeof(size));
	uint64_t args[4]={race->interface,efi_supplicant_80211_supported_akm_suites,
		scratch+OFF_DATA+0x300,scratch+OFF_DATA+0x340};
	race->status=invoke(EFI_WIFI_SUPPLICANT_GET,args);
	return race->status==EFI_SUCCESS?0:EIO;
}

static bool child_method_removal_lifetime(void){
	efi_wifi_state*state=efi_provider_state(domain,EFI_PROVIDER_WIFI);
	efi_wifi_station*station=state&&state->stations?
		container_of(list_first(state->stations),efi_wifi_station,node):NULL;
	uintn_t binding=0,handle=0,interface=0,backing=0;
	if(!station||efi_protocol_lookup(
		domain,wifi,&gEfiSupplicantServiceBindingProtocolGuid,&binding
	)||!binding)return false;
	uint64_t create_args[2]={binding,scratch+OFF_DATA+0x400};
	*(uintn_t *)at(OFF_DATA + 0x400) = 0;
	if(invoke(EFI_WIFI_SUPPLICANT_CREATE_CHILD,create_args)!=EFI_SUCCESS)return false;
	handle=*(uintn_t*)at(OFF_DATA+0x400);
	if(!handle||efi_protocol_lookup(domain,handle,&gEfiSupplicantProtocolGuid,&interface)||!interface){
		if(handle)(void)efi_wifi_destroy_child(domain,station,handle);
		return false;
	}
	efi_wifi_child*child=NULL;
	mutex_lock_uninterruptible(&state->lock);
	for(list*l=list_first(station->children);l;l=list_next(l)){
		container_val(candidate,l,efi_wifi_child,node);
		if(candidate->handle==handle){
			child=candidate;
			backing=child->backing;
			break;
		}
	}
	mutex_unlock(&state->lock);
	if(!child){
		(void)efi_wifi_destroy_child(domain,station,handle);
		return false;
	}
	wifi_child_method_race race={.child_object=child,.interface=interface};
	efi_wifi_test_set_child_call_hook(block_wifi_child_method,&race);
	task*worker=task_create_kernel_ex(
		"efi-wifi-child-call",wifi_child_method_worker,&race,TASK_PRIORITY_DEFAULT,false
	);
	if(!worker){
		efi_wifi_test_set_child_call_hook(NULL,NULL);
		(void)efi_wifi_destroy_child(domain,station,handle);
		return false;
	}
	if(task_start(worker)){
		task_free(worker);
		efi_wifi_test_set_child_call_hook(NULL,NULL);
		(void)efi_wifi_destroy_child(domain,station,handle);
		return false;
	}
	selftest_wait_while(!__atomic_load_n(&race.entered,__ATOMIC_ACQUIRE))task_yield();
	bool entered=__atomic_load_n(&race.entered,__ATOMIC_ACQUIRE);
	efi_status removed=entered?efi_wifi_destroy_child(domain,station,handle):EFI_ABORTED;
	efi_status retained=entered?efi_domain_protect_owned(
		domain,backing,1,efi_bs_data,VM_READ|VM_WRITE
	):EFI_ABORTED;
	__atomic_store_n(&race.release,true,__ATOMIC_RELEASE);
	int worker_code=0;
	int worker_join=task_join(worker,&worker_code);
	efi_wifi_test_set_child_call_hook(NULL,NULL);
	efi_status freed=efi_domain_protect_owned(domain,backing,1,efi_bs_data,VM_READ|VM_WRITE);
	if(removed!=EFI_SUCCESS)(void)efi_wifi_destroy_child(domain,station,handle);
	return entered&&removed==EFI_SUCCESS&&retained==EFI_SUCCESS&&!worker_join&&!worker_code&&
		race.status==EFI_SUCCESS&&race.observed_backing==backing&&freed==EFI_NOT_FOUND;
}

typedef struct wifi_child_fixture{
	efi_wifi_state*state;
	efi_wifi_station*station;
	efi_wifi_child*child;
	uintn_t handle;
	uintn_t interface;
	uintn_t backing;
}wifi_child_fixture;

static efi_status capture_child_interface(uintn_t interface,void*context){
	*(uintn_t*)context=interface;
	return EFI_SUCCESS;
}

static bool create_test_child(wifi_child_fixture*fixture){
	fixture->state=efi_provider_state(domain,EFI_PROVIDER_WIFI);
	if(fixture->state){
		/* Discovery publishes the protocols before it lists the station, both under this lock. */
		mutex_lock_uninterruptible(&fixture->state->lock);
		fixture->station=fixture->state->stations?
			container_of(list_first(fixture->state->stations),efi_wifi_station,node):NULL;
		mutex_unlock(&fixture->state->lock);
	}
	uintn_t binding=0;
	if(!fixture->station||efi_protocol_lookup(
		domain,wifi,&gEfiSupplicantServiceBindingProtocolGuid,&binding
	)||!binding)return false;
	uint64_t args[2]={binding,scratch+OFF_DATA+0x400};
	*(uintn_t *)at(OFF_DATA + 0x400) = 0;
	if(invoke(EFI_WIFI_SUPPLICANT_CREATE_CHILD,args)!=EFI_SUCCESS)return false;
	fixture->handle=*(uintn_t*)at(OFF_DATA+0x400);
	if(!fixture->handle||efi_protocol_lookup(
		domain,fixture->handle,&gEfiSupplicantProtocolGuid,&fixture->interface
	)||!fixture->interface){
		if(fixture->handle)(void)efi_wifi_destroy_child(
			domain,fixture->station,fixture->handle
		);
		return false;
	}
	mutex_lock_uninterruptible(&fixture->state->lock);
	for(list*l=list_first(fixture->station->children);l;l=list_next(l)){
		container_val(child,l,efi_wifi_child,node);
		if(child->handle!=fixture->handle)continue;
		fixture->child=child;
		fixture->backing=child->backing;
		break;
	}
	mutex_unlock(&fixture->state->lock);
	if(fixture->child)return true;
	(void)efi_wifi_destroy_child(domain,fixture->station,fixture->handle);
	return false;
}

static bool station_stub_probe(uintn_t parent);

static bool child_backing_aliases_rejected(void){
	wifi_child_fixture fixture={0};
	uintn_t binding=0,cross=0,observed=0,observed_cross=0;
	bool same_installed=false,cross_installed=false,result=false;
	if(!create_test_child(&fixture)||efi_protocol_lookup(
		domain,wifi,&gEfiSupplicantServiceBindingProtocolGuid,&binding
	))goto done;
	efi_protocol_binding same={backing_alias_wifi_guid,fixture.backing+8};
	if(efi_protocol_install_many(domain,&fixture.handle,&same,1,false,false,NULL,NULL)!=EFI_SUCCESS)
		goto done;
	same_installed=true;
	efi_protocol_binding cross_pair={backing_cross_wifi_guid,fixture.backing};
	if(efi_protocol_install_many(domain,&cross,&cross_pair,1,true,false,NULL,NULL)!=EFI_SUCCESS)
		goto done;
	cross_installed=true;
	uint64_t destroy_args[]={binding,fixture.handle};
	efi_status blocked=invoke(EFI_WIFI_SUPPLICANT_DESTROY_CHILD,destroy_args);
	efi_status retained=efi_domain_protect_owned(
		domain,fixture.backing,1,efi_bs_data,VM_READ|VM_WRITE
	);
	bool aliases=efi_protocol_lookup(domain,fixture.handle,
		&backing_alias_wifi_guid,&observed)==EFI_SUCCESS&&observed==fixture.backing+8&&
		efi_protocol_lookup(domain,cross,&backing_cross_wifi_guid,
		&observed_cross)==EFI_SUCCESS&&observed_cross==fixture.backing;
	(void)efi_protocol_uninstall_many(domain,fixture.handle,&same,1);
	same_installed=false;
	(void)efi_protocol_uninstall_many(domain,cross,&cross_pair,1);
	cross_installed=false;
	efi_status destroyed=invoke(EFI_WIFI_SUPPLICANT_DESTROY_CHILD,destroy_args);
	efi_status freed=efi_domain_protect_owned(
		domain,fixture.backing,1,efi_bs_data,VM_READ|VM_WRITE
	);
	result=blocked==EFI_ACCESS_DENIED&&retained==EFI_SUCCESS&&aliases&&
		destroyed==EFI_SUCCESS&&freed==EFI_NOT_FOUND;
done:
	if(same_installed)(void)efi_protocol_uninstall_many(domain,fixture.handle,
		&(efi_protocol_binding){backing_alias_wifi_guid,fixture.backing+8},1);
	if(cross_installed){
		(void)efi_protocol_uninstall_many(domain,cross,
			&(efi_protocol_binding){backing_cross_wifi_guid,fixture.backing},1);
		efi_protocol_remove_handle(domain,cross);
	}
	if(fixture.child&&efi_protocol_handle_valid(domain,fixture.handle))
		(void)efi_wifi_destroy_child(domain,fixture.station,fixture.handle);
	return result;
}

static bool station_removal_aliases_rejected(
	bool parent_alias,bool stub_alias,bool child_alias
){
	wifi_child_fixture fixture={0};
	efi_wifi_state*state;
	uintn_t parent=0,backing=0,stubs=0,child_backing=0,observed=0;
	uintn_t parent_alias_handle=0,stub_alias_handle=0,child_alias_handle=0;
	bool result=false;
	if(!create_test_child(&fixture))return false;
	state=fixture.state;
	parent=fixture.station->handle;
	backing=fixture.station->backing;
	stubs=fixture.station->stubs;
	child_backing=fixture.backing;
	if(!parent||!backing||!stubs||!child_backing)goto done;
	if(parent_alias&&efi_protocol_install(
		domain,&parent_alias_handle,&parent_backing_wifi_guid,backing,true
	)!=EFI_SUCCESS)goto done;
	if(stub_alias&&efi_protocol_install(
		domain,&stub_alias_handle,&stub_alias_wifi_guid,stubs,true
	)!=EFI_SUCCESS)goto done;
	if(child_alias&&efi_protocol_install(
		domain,&child_alias_handle,&child_alias_wifi_guid,child_backing,true
	)!=EFI_SUCCESS)goto done;
	/* The netdev stays, so discovery would rebuild the station; the next refresh restarts it. */
	efi_provider_discovery_stop(domain);
	mutex_lock_uninterruptible(&state->lock);
	list_obj_strip(&state->stations,&fixture.station->node);
	mutex_unlock(&state->lock);
	efi_wifi_station_put(fixture.station);
	fixture.station=NULL;
	efi_status blocked=efi_protocol_remove_handle(domain,parent);
	efi_status retained_backing=efi_domain_protect_owned(
		domain,backing,1,efi_bs_data,VM_READ|VM_WRITE
	);
	efi_status retained_stubs=efi_domain_protect_owned(
		domain,stubs,1,efi_bs_code,VM_READ|VM_EXEC
	);
	bool observed_alias=!parent_alias||(
		efi_protocol_lookup(domain,parent_alias_handle,
			&parent_backing_wifi_guid,&observed)==EFI_SUCCESS&&observed==backing
	);
	bool child_live=child_alias&&efi_protocol_handle_valid(domain,fixture.handle);
	if(stub_alias_handle){
		(void)efi_protocol_remove_handle(domain,stub_alias_handle);
		stub_alias_handle=0;
	}
	if(child_alias_handle){
		(void)efi_protocol_remove_handle(domain,child_alias_handle);
		child_alias_handle=0;
	}
	efi_status child_removed=EFI_SUCCESS;
	if(efi_protocol_handle_valid(domain,fixture.handle))child_removed=
		efi_protocol_remove_handle(domain,fixture.handle);
	bool child_gone=!efi_protocol_handle_valid(domain,fixture.handle);
	bool stubs_live=station_stub_probe(parent);
	if(parent_alias_handle){
		(void)efi_protocol_remove_handle(domain,parent_alias_handle);
		parent_alias_handle=0;
	}
	efi_status parent_removed=efi_protocol_remove_handle(domain,parent);
	efi_status backing_freed=efi_protocol_free_owned_guarded(domain,backing,1);
	efi_status stubs_freed=efi_protocol_free_owned_guarded(domain,stubs,1);
	result=(parent_alias?blocked==EFI_ACCESS_DENIED:blocked==EFI_SUCCESS)&&
		retained_backing==(parent_alias?EFI_SUCCESS:EFI_NOT_FOUND)&&
		retained_stubs==((parent_alias||stub_alias||child_alias)?
			EFI_SUCCESS:EFI_NOT_FOUND)&&
		observed_alias&&parent_removed==EFI_SUCCESS&&
		child_removed==EFI_SUCCESS&&child_gone&&stubs_live&&
		(backing_freed==EFI_SUCCESS||backing_freed==EFI_NOT_FOUND)&&
		(stubs_freed==EFI_SUCCESS||stubs_freed==EFI_NOT_FOUND)&&
		efi_domain_protect_owned(domain,backing,1,efi_bs_data,VM_READ|VM_WRITE)==EFI_NOT_FOUND&&
		efi_domain_protect_owned(domain,stubs,1,efi_bs_code,VM_READ|VM_EXEC)==EFI_NOT_FOUND;
	if(!result)log_error(
		"Wi-Fi aliases p/s/c=%u/%u/%u remove=%lx retain=%lx/%lx "
		"child-remove=%lx parent-remove=%lx free=%lx/%lx child=%u stubs=%u alias=%u",
		parent_alias,stub_alias,child_alias,blocked,retained_backing,retained_stubs,
		child_removed,parent_removed,backing_freed,stubs_freed,child_live,stubs_live,
		observed_alias
	);
done:
	if(child_alias_handle)efi_protocol_remove_handle(domain,child_alias_handle);
	if(stub_alias_handle)efi_protocol_remove_handle(domain,stub_alias_handle);
	if(parent_alias_handle)efi_protocol_remove_handle(domain,parent_alias_handle);
	if(fixture.station){
		mutex_lock_uninterruptible(&state->lock);
		list_obj_strip(&state->stations,&fixture.station->node);
		mutex_unlock(&state->lock);
		efi_wifi_station_put(fixture.station);
	}
	if(!result)log_error("Wi-Fi station parent/stub alias test failed");
	return result;
}

static bool station_stub_probe(uintn_t parent){
	uintn_t interface=0;
	if(!parent||efi_protocol_lookup(
		domain,parent,&gEfiSupplicantProtocolGuid,&interface
	)!=EFI_SUCCESS||!interface)return false;
	efi_supplicant_protocol protocol={0};
	memcpy(&protocol,(void*)mm_phys_to_virt(interface),sizeof(protocol));
	if(!protocol.get_data)return false;
	uint64_t args[]={
		interface,efi_supplicant_80211_supported_akm_suites,
		scratch+OFF_DATA+0x300,scratch+OFF_DATA+0x340};
	return invoke_protocol_stub(domain,(uintn_t)protocol.get_data,args)==EFI_INVALID_PARAMETER;
}

static bool station_two_child_aliases_rejected(void){
	wifi_child_fixture first={0},second={0};
	efi_wifi_state*state=NULL;
	uintn_t parent=0,backing=0,stubs=0;
	uintn_t parent_alias=0,first_alias=0,second_alias=0;
	bool detached=false,result=false;
	if(!create_test_child(&first)||!create_test_child(&second)||
		first.station!=second.station)goto done;
	state=first.state;
	parent=first.station->handle;
	backing=first.station->backing;
	stubs=first.station->stubs;
	if(!parent||!backing||!stubs||!first.backing||!second.backing)goto done;
	if(efi_protocol_install(
		domain,&parent_alias,&parent_backing_wifi_guid,backing,true
	)!=EFI_SUCCESS||efi_protocol_install(
		domain,&first_alias,&child_alias_wifi_guid,first.backing,true
	)!=EFI_SUCCESS||efi_protocol_install(
		domain,&second_alias,&child_alias_wifi_guid2,second.backing,true
	)!=EFI_SUCCESS)goto done;
	efi_provider_discovery_stop(domain);
	mutex_lock_uninterruptible(&state->lock);
	list_obj_strip(&state->stations,&first.station->node);
	mutex_unlock(&state->lock);
	efi_wifi_station_put(first.station);
	first.station=NULL;
	second.station=NULL;
	detached=true;
	efi_status blocked=efi_protocol_remove_handle(domain,parent);
	efi_status parent_retained=efi_domain_protect_owned(
		domain,backing,1,efi_bs_data,VM_READ|VM_WRITE
	);
	efi_status stubs_retained=efi_domain_protect_owned(
		domain,stubs,1,efi_bs_code,VM_READ|VM_EXEC
	);
	bool first_alias_live=efi_protocol_handle_valid(domain,first_alias);
	bool second_alias_live=efi_protocol_handle_valid(domain,second_alias);
	if(first_alias_live){
		(void)efi_protocol_remove_handle(domain,first_alias);
		first_alias=0;
	}
	efi_status first_removed=efi_protocol_handle_valid(domain,first.handle)?
		efi_protocol_remove_handle(domain,first.handle):EFI_SUCCESS;
	bool first_gone=!efi_protocol_handle_valid(domain,first.handle);
	bool stubs_after_first=station_stub_probe(parent);
	if(second_alias_live){
		(void)efi_protocol_remove_handle(domain,second_alias);
		second_alias=0;
	}
	efi_status second_removed=efi_protocol_handle_valid(domain,second.handle)?
		efi_protocol_remove_handle(domain,second.handle):EFI_SUCCESS;
	bool second_gone=!efi_protocol_handle_valid(domain,second.handle);
	bool stubs_after_second=station_stub_probe(parent);
	(void)efi_protocol_remove_handle(domain,parent_alias);
	parent_alias=0;
	efi_status parent_removed=efi_protocol_remove_handle(domain,parent);
	result=blocked==EFI_ACCESS_DENIED&&parent_retained==EFI_SUCCESS&&
		stubs_retained==EFI_SUCCESS&&first_removed==EFI_SUCCESS&&first_gone&&
		second_removed==EFI_SUCCESS&&second_gone&&stubs_after_first&&
		stubs_after_second&&parent_removed==EFI_SUCCESS&&
		efi_domain_protect_owned(domain,backing,1,efi_bs_data,VM_READ|VM_WRITE)==EFI_NOT_FOUND&&
		efi_domain_protect_owned(domain,stubs,1,efi_bs_code,VM_READ|VM_EXEC)==EFI_NOT_FOUND;
	if(!result)log_error(
		"Wi-Fi two-child aliases remove=%lx retain=%lx/%lx child=%lx/%lx "
		"gone=%u/%u stubs=%u/%u parent=%lx",
		blocked,parent_retained,stubs_retained,first_removed,second_removed,
		first_gone,second_gone,stubs_after_first,stubs_after_second,parent_removed
	);
done:
	if(first_alias)efi_protocol_remove_handle(domain,first_alias);
	if(second_alias)efi_protocol_remove_handle(domain,second_alias);
	if(parent_alias)efi_protocol_remove_handle(domain,parent_alias);
	if(!detached&&first.station&&efi_protocol_handle_valid(domain,first.handle))
		(void)efi_wifi_destroy_child(domain,first.station,first.handle);
	if(!detached&&second.station&&second.station==first.station&&
		efi_protocol_handle_valid(domain,second.handle))
		(void)efi_wifi_destroy_child(domain,second.station,second.handle);
	if(detached&&parent)efi_protocol_remove_handle(domain,parent);
	return result;
}

static bool child_uninstall_failure_retains_owner(void){
	wifi_child_fixture fixture={0};
	uintn_t opened=0;
	if(!create_test_child(&fixture))return false;
	if(efi_protocol_open(
		domain,fixture.handle,&gEfiSupplicantProtocolGuid,
		fixture.station->handle,fixture.handle,
		EFI_PROTOCOL_OPEN_DRIVER,capture_child_interface,&opened
	)!=EFI_SUCCESS||opened!=fixture.interface){
		(void)efi_wifi_destroy_child(domain,fixture.station,fixture.handle);
		return false;
	}
	efi_status removed=efi_wifi_destroy_child(domain,fixture.station,fixture.handle);
	efi_status retained=efi_domain_protect_owned(
		domain,fixture.backing,1,efi_bs_data,VM_READ|VM_WRITE
	);
	uintn_t interface=0;
	efi_status lookup=efi_protocol_lookup(
		domain,fixture.handle,&gEfiSupplicantProtocolGuid,&interface
	);
	efi_status closed=efi_protocol_close(
		domain,fixture.handle,&gEfiSupplicantProtocolGuid,
		fixture.station->handle,fixture.handle
	);
	efi_status retried=efi_wifi_destroy_child(domain,fixture.station,fixture.handle);
	efi_status freed=efi_domain_protect_owned(
		domain,fixture.backing,1,efi_bs_data,VM_READ|VM_WRITE
	);
	return removed==EFI_ACCESS_DENIED&&retained==EFI_SUCCESS&&lookup==EFI_SUCCESS&&
		interface==fixture.interface&&closed==EFI_SUCCESS&&retried==EFI_SUCCESS&&
		freed==EFI_NOT_FOUND;
}

static bool child_uninstall_allocation_failure_retains_owner(void){
	wifi_child_fixture fixture={0};
	efi_domain_info before,failed,after,final;
	if(efi_domain_query(domain,&before)||!create_test_child(&fixture))return false;
	efi_protocol_test_fail_next_uninstall_allocation(domain);
	efi_status removed=efi_wifi_destroy_child(domain,fixture.station,fixture.handle);
	efi_status retained=efi_domain_protect_owned(
		domain,fixture.backing,1,efi_bs_data,VM_READ|VM_WRITE
	);
	uintn_t interface=0;
	efi_status lookup=efi_protocol_lookup(
		domain,fixture.handle,&gEfiSupplicantProtocolGuid,&interface
	);
	if(removed!=EFI_OUT_OF_RESOURCES||retained!=EFI_SUCCESS||lookup!=EFI_SUCCESS||
		interface!=fixture.interface||efi_domain_query(domain,&failed)){
		if(lookup==EFI_SUCCESS)(void)efi_wifi_destroy_child(
			domain,fixture.station,fixture.handle
		);
		return false;
	}
	if(efi_wifi_destroy_child(domain,fixture.station,fixture.handle)!=EFI_SUCCESS||
		efi_domain_query(domain,&after))return false;
	efi_status backing_status=efi_domain_protect_owned(
		domain,fixture.backing,1,efi_bs_data,VM_READ|VM_WRITE
	);
	efi_status final_destroy=efi_wifi_destroy_child(
		domain,fixture.station,fixture.handle
	);
	return before.free_pages>=2&&failed.free_pages==before.free_pages-2&&
		after.free_pages==before.free_pages&&backing_status==EFI_NOT_FOUND&&
		final_destroy==EFI_INVALID_PARAMETER&&!efi_domain_query(domain,&final)&&
		final.free_pages==before.free_pages;
}

typedef struct wifi_token_observation{
	efi_wifi_operation_kind kind;
	uintn_t address;
	efi_domain*domain;
	uintn_t status_page;
	efi_status status;
	uintn_t result;
	efi_status protection_status;
	bool protect_status;
	bool observed;
}wifi_token_observation;

static void observe_token_publication(void*data){
	wifi_token_observation*observation=data;
	if(observation->kind==EFI_WIFI_OPERATION_SCAN){
		efi_80211_get_networks_token*token=(void*)mm_phys_to_virt(observation->address);
		observation->status=token->status;
		observation->result=(uintn_t)token->result;
	}else{
		efi_80211_connect_network_token*token=(void*)mm_phys_to_virt(observation->address);
		observation->status=token->status;
		observation->result=token->result_code;
	}
	if(observation->protect_status)observation->protection_status=efi_domain_protect_owned(
		observation->domain,observation->status_page,1,efi_bs_data,VM_READ
	);
	observation->observed=true;
}

static bool finish_unwritable_token_page(efi_wifi_operation_kind kind,bool status_page){
	efi_wifi_state*state=efi_provider_state(domain,EFI_PROVIDER_WIFI);
	efi_wifi_station*station=state&&state->stations?
		container_of(list_first(state->stations),efi_wifi_station,node):NULL;
	uintn_t pages=0,event=make_event();
	uintn_t readonly_page=0;
	mm_user_pages*pinned=NULL;
	efi_wifi_operation*operation=NULL;
	bool readonly=false,registered=false;
	if(!state||!station||!event||!wait_idle(state)||
		efi_domain_allocate_owned(domain,efi_bs_data,2,VM_READ|VM_WRITE,&pages)!=EFI_SUCCESS)goto done;
	size_t token_size=kind==EFI_WIFI_OPERATION_SCAN?
		sizeof(efi_80211_get_networks_token):sizeof(efi_80211_connect_network_token);
	size_t status_offset=kind==EFI_WIFI_OPERATION_SCAN?
		offsetof(efi_80211_get_networks_token,status):
		offsetof(efi_80211_connect_network_token,status);
	size_t result_offset=kind==EFI_WIFI_OPERATION_SCAN?
			offsetof(efi_80211_get_networks_token,result):
			offsetof(efi_80211_connect_network_token,result_code);
	uintn_t token_address;
	if(status_page){
		token_address=pages+PAGE_SIZE-sizeof(efi_status)-status_offset;
		readonly_page=pages;
	}else{
		token_address=pages+PAGE_SIZE-result_offset;
		readonly_page=pages+PAGE_SIZE;
	}
	if(kind==EFI_WIFI_OPERATION_SCAN){
		efi_80211_get_networks_token*token=(void*)mm_phys_to_virt(token_address);
		memzero(token,sizeof(*token));
		token->event=(efi_event)event;
		token->status=EFI_NOT_READY;
		token->result=(void*)UINTN_MAX;
	}else{
		efi_80211_connect_network_token*token=(void*)mm_phys_to_virt(token_address);
		memzero(token,sizeof(*token));
		token->event=(efi_event)event;
		token->status=EFI_NOT_READY;
		token->result_code=(efi_80211_connect_network_result_code)99;
	}
	if(efi_domain_protect_owned(
		domain,readonly_page,1,efi_bs_data,VM_READ
	)!=EFI_SUCCESS)goto done;
	readonly=true;
	pinned=mm_user_pages_pin_sparse(domain->mm,pages,2*PAGE_SIZE,MM_PIN_READ|MM_PIN_WRITE);
	operation=zalloc(sizeof(*operation));
	if(!pinned||!operation||efi_event_pin(domain,event,&operation->event)!=EFI_SUCCESS)goto done;
	operation->station=station;
	operation->has_event=true;
	operation->token_pages=pinned;
	pinned=NULL;
	operation->token=token_address;
	operation->token_offset=token_address-pages;
	operation->token_size=token_size;
	operation->kind=kind;
	mutex_lock_uninterruptible(&state->lock);
	if(!state->stopping&&!station->removed&&!station->busy&&!state->operation_count){
		station->refs++;
		station->busy=true;
		list_obj_add(&state->operations,&operation->node);
		state->operation_count++;
		registered=true;
	}
	mutex_unlock(&state->lock);
	if(!registered)goto done;
	efi_domain_ref(domain);
	wifi_token_observation observation={.kind=kind,.address=token_address};
	efi_wifi_test_set_token_publish_hook(observe_token_publication,&observation);
	efi_wifi_test_finish_operation(operation,EFI_SUCCESS,connect_success);
	efi_wifi_test_set_token_publish_hook(NULL,NULL);
	operation=NULL;
	bool status_unchanged,result_unchanged;
	if(kind==EFI_WIFI_OPERATION_SCAN){
		efi_80211_get_networks_token*token=(void*)mm_phys_to_virt(token_address);
		status_unchanged=token->status==(status_page?EFI_NOT_READY:EFI_INVALID_PARAMETER);
		result_unchanged=(uintn_t)token->result==UINTN_MAX;
	}else{
		efi_80211_connect_network_token*token=(void*)mm_phys_to_virt(token_address);
		status_unchanged=token->status==(status_page?EFI_NOT_READY:EFI_INVALID_PARAMETER);
		result_unchanged=token->result_code==(efi_80211_connect_network_result_code)99;
	}
	bool observed=status_page?
		observation.observed&&observation.status==EFI_NOT_READY&&
		observation.result!=(kind==EFI_WIFI_OPERATION_SCAN?UINTN_MAX:99):
		observation.observed&&observation.status==EFI_NOT_READY&&
		observation.result==(kind==EFI_WIFI_OPERATION_SCAN?UINTN_MAX:99);
	registered=observed&&!signaled(event)&&status_unchanged&&
		(status_page?!result_unchanged:result_unchanged);
done:
	if(operation){
		if(operation->event)efi_event_release(domain,operation->event);
		if(operation->token_pages)mm_user_pages_unref(operation->token_pages);
		free(operation);
	}
	if(pinned)mm_user_pages_unref(pinned);
	if(readonly)(void)efi_domain_protect_owned(
		domain,readonly_page,1,efi_bs_data,VM_READ|VM_WRITE
	);
	if(event)(void)efi_event_close(domain,event);
	if(pages)(void)efi_domain_free_owned(domain,pages,2);
	return registered;
}

static bool completion_rejects_unwritable_token_fields(void){
	return finish_unwritable_token_page(EFI_WIFI_OPERATION_SCAN,false)&&
		finish_unwritable_token_page(EFI_WIFI_OPERATION_CONNECT,false)&&
		finish_unwritable_token_page(EFI_WIFI_OPERATION_SCAN,true)&&
		finish_unwritable_token_page(EFI_WIFI_OPERATION_CONNECT,true);
}

static bool scan_status_failure_preserves_result(void){
	static wifi_token_observation observation;
	efi_wifi_state*state=efi_provider_state(domain,EFI_PROVIDER_WIFI);
	efi_wifi_station*station=state&&state->stations?
		container_of(list_first(state->stations),efi_wifi_station,node):NULL;
	uintn_t pages=0,event=0,published=0;
	bool hook=false,started=false,idle=true,status_readonly=false,closed=false,success=false;
	if(!state||!station||!wait_idle(state)||efi_domain_allocate_owned(
		domain,efi_bs_data,2,VM_READ|VM_WRITE,&pages
	)!=EFI_SUCCESS)return false;
	if(!(event=make_event()))goto out;
	uintn_t token_address=pages+PAGE_SIZE-sizeof(efi_status)-
		offsetof(efi_80211_get_networks_token,status);
	efi_80211_get_networks_token*token=(void*)mm_phys_to_virt(token_address);
	memzero(token,sizeof(*token));
	token->event=(efi_event)event;
	token->status=EFI_NOT_READY;
	observation=(wifi_token_observation){
		.kind=EFI_WIFI_OPERATION_SCAN,
		.address=token_address,
		.domain=domain,
		.status_page=pages,
		.protect_status=true,
	};
	efi_wifi_test_set_token_publish_hook(observe_token_publication,&observation);
	hook=true;
	uint64_t args[2]={wifi,token_address};
	if(invoke(EFI_WIFI_GET_NETWORKS,args)!=EFI_SUCCESS)goto out;
	started=true;
	idle=wait_idle(state);
	if(!idle){
		(void)efi_event_close(domain,event);
		closed=true;
		idle=wait_idle(state);
	}
	if(!idle)goto out;
	if(hook){
		efi_wifi_test_set_token_publish_hook(NULL,NULL);
		hook=false;
	}
	status_readonly=observation.protection_status==EFI_SUCCESS;
	if(!observation.observed||!status_readonly||
		efi_domain_protect_owned(domain,pages,1,efi_bs_data,VM_READ|VM_WRITE)!=EFI_SUCCESS)goto out;
	status_readonly=false;
	published=(uintn_t)token->result;
	size_t extent=0;
	if(token->status!=EFI_NOT_READY||signaled(event)||!published||
		observation.status!=EFI_NOT_READY||observation.result!=published||
		efi_domain_pool_extent(domain,published,&extent)!=EFI_SUCCESS||!extent)goto out;
	efi_80211_get_networks_result*result=(void*)mm_phys_to_virt(published);
	bool found=false;
	for(unsigned i=0;i<result->num_of_network_desc;i++){
		efi_80211_ssid*ssid=&result->network_desc[i].network.ssid;
		if(ssid->ssid_len==9&&!memcmp(ssid->ssid,"aux-hwsim",9))found=true;
	}
	if(!found||efi_domain_free_pool(domain,published)!=EFI_SUCCESS)goto out;
	token->result=NULL;
	published=0;
	success=true;
out:
	if(hook)efi_wifi_test_set_token_publish_hook(NULL,NULL);
	if(started&&!idle){
		if(!closed)(void)efi_event_close(domain,event);
		closed=true;
		idle=wait_idle(state);
	}
	if(!idle)return false;
	if(status_readonly)(void)efi_domain_protect_owned(
		domain,pages,1,efi_bs_data,VM_READ|VM_WRITE
	);
	if(published)(void)efi_domain_free_pool(domain,published);
	if(event&&!closed)(void)efi_event_close(domain,event);
	if(pages)(void)efi_domain_free_owned(domain,pages,2);
	return success;
}

static bool connect_network(unsigned akm_type,unsigned timeout,bool expect_success,efi_80211_connect_network_result_code*code){
	efi_80211_network*network=at(OFF_NETWORK);
	efi_80211_akm_suite_selector*suites=at(OFF_AKM);
	efi_80211_connect_network_data*data=at(OFF_DATA);
	efi_80211_connect_network_token*token=at(OFF_TOKEN);
	uintn_t token_event=make_event();
	if(!token_event)return false;
	memzero(network,sizeof(*network));
	network->bss_type=ieee_infrastructure_bss;
	network->ssid.ssid_len=9;
	memcpy(network->ssid.ssid,"aux-hwsim",9);
	if(akm_type){
		suites->akm_suite_count=1;
		suites->akm_suite_list[0]=(efi_80211_suite_selector){{0x00,0x0f,0xac},akm_type};
		network->akm_suite=(void*)(scratch+OFF_AKM);
	}
	memzero(data,sizeof(*data));
	data->network=(void*)(scratch+OFF_NETWORK);
	data->failure_timeout=timeout;
	memzero(token,sizeof(*token));
	token->event=(efi_event)token_event;
	token->status=EFI_NOT_READY;
	token->data=(void*)(scratch+OFF_DATA);
	uint64_t args[2]={wifi,scratch+OFF_TOKEN};
	efi_status start=invoke(EFI_WIFI_CONNECT_NETWORK,args);
	if(start){
		log_error("ConnectNetwork start failed: 0x%llx",(unsigned long long)start);
		return false;
	}
	if(!wait_token(&token->status,token_event)){
		log_error("connect token status 0x%llx result %u",(unsigned long long)token->status,token->result_code);
		return false;
	}
	if(code)*code=token->result_code;
	if(expect_success)return token->status==EFI_SUCCESS&&token->result_code==connect_success;
	return token->status==EFI_SUCCESS&&token->result_code==connect_failed_reason_unspecified;
}

static const u8 efi_wifi_bssid[6] = { 2, 0, 0, 0, 0, 4 };

static bool create_peer(bool secure,bool sae){
	struct wireless_peer*peer=secure?wireless_peer_create_secure():wireless_peer_create();
	if(!peer)return false;
	memcpy(peer->addr, efi_wifi_bssid, sizeof(efi_wifi_bssid));
	if(sae){
		peer->sae_mode=true;
		peer->igtk=(struct ieee80211_key){.valid=true,.conf={.cipher=WLAN_CIPHER_SUITE_AES_CMAC,.keyidx=4,.keylen=16}};
		peer->bigtk=(struct ieee80211_key){.valid=true,.conf={.cipher=WLAN_CIPHER_SUITE_AES_CMAC,.keyidx=6,.keylen=16}};
		if(hwrng_read_random(peer->igtk.conf.key,16,false)||hwrng_read_random(peer->bigtk.conf.key,16,false)){
			wireless_peer_destroy(peer);
			return false;
		}
	}
	efi_wifi_peer=peer;
	return true;
}
static struct ieee80211_hw*hw;
static u8 station[6] = { 2, 0, 0, 0, 0, 3 };

static bool scan_idle(void){
	selftest_wait_while(__atomic_load_n(&hw->wiphy->scanning,__ATOMIC_ACQUIRE)){
		task_yield();
	}
	return true;
}

/* Keeps the station's running software scan from finishing until release_scan(). */
static bool hold_scan(int64_t*cookie){
	struct wiphy*p=hw->wiphy;
	selftest_wait_while(!__atomic_load_n(&p->scanning,__ATOMIC_ACQUIRE)){
		task_yield();
	}
	mutex_lock_uninterruptible(&p->lock);
	bool running=p->scanning;
	*cookie=(int64_t)p->scan_cookie;
	hw_to_local(hw)->scan_due=timer_read_milliseconds()+60000;
	mutex_unlock(&p->lock);
	return running;
}

static void release_scan(void){
	struct ieee80211_local*l=hw_to_local(hw);
	mutex_lock_uninterruptible(&hw->wiphy->lock);
	l->scan_due=0;
	mutex_unlock(&hw->wiphy->lock);
	mod_delayed_work(l->workqueue,&l->scan_work,0);
}

static uintn_t start_scan(bool hidden){
	efi_80211_get_networks_token*token=at(OFF_TOKEN);
	uintn_t event=make_event();
	if(!event)return 0;
	memzero(token,sizeof(*token));
	token->event=(efi_event)event;
	token->status=EFI_NOT_READY;
	if(hidden){
		efi_80211_get_networks_data*data=at(OFF_DATA);
		memzero(data,sizeof(*data));
		data->num_of_ssid=1;
		data->ssid_list[0].ssid_len=9;
		memcpy(data->ssid_list[0].ssid,"aux-hwsim",9);
		token->data=(void*)(scratch+OFF_DATA);
	}
	uint64_t args[2]={wifi,scratch+OFF_TOKEN};
	if(invoke(EFI_WIFI_GET_NETWORKS,args)){
		(void)efi_event_close(domain,event);
		return 0;
	}
	return event;
}

/* Cancels a GetNetworks while its cfg80211 scan runs, leaving that scan held. */
static bool cancel_running_scan(efi_wifi_state*state,int64_t*cookie){
	efi_80211_get_networks_token*token=at(OFF_TOKEN);
	if(!state||!wait_idle(state)||!scan_idle())return false;
	uintn_t event=start_scan(false);
	if(!event)return false;
	bool held=hold_scan(cookie);
	bool closed=efi_event_close(domain,event)==EFI_SUCCESS;
	return held&&closed&&wait_idle(state)&&token->status==EFI_ABORTED;
}

/* Waits for the scan token, frees its result and reports whether it listed the access point. */
static bool scan_found_peer(efi_wifi_state*state,uintn_t event){
	efi_80211_get_networks_token*token=at(OFF_TOKEN);
	bool done=wait_token(&token->status,event)&&wait_idle(state);
	bool found=false;
	if(done&&token->status==EFI_SUCCESS&&token->result){
		efi_80211_get_networks_result*result=(void*)mm_phys_to_virt((uintn_t)token->result);
		for(unsigned i=0;i<result->num_of_network_desc;i++){
			efi_80211_ssid*ssid=&result->network_desc[i].network.ssid;
			if(ssid->ssid_len==9&&!memcmp(ssid->ssid,"aux-hwsim",9))found=true;
		}
		found&=efi_domain_free_pool(domain,(uintn_t)token->result)==EFI_SUCCESS;
		token->result=NULL;
	}
	(void)efi_event_close(domain,event);
	return found;
}

/* A scan no GetNetworks asked for, held running: a cancelled request leaves none, it stops its own. */
static bool start_held_scan(int64_t*cookie){
	struct wiphy*p=hw->wiphy;
	struct cfg80211_scan_request scan={.active=true};
	mutex_lock_uninterruptible(&p->lock);
	for(size_t i=0;i<p->n_channels;i++)
		if(!(p->channels[i].flags&IEEE80211_CHAN_DISABLED))
			scan.freqs[scan.n_channels++]=p->channels[i].center_freq;
	bool started=!cfg80211_start_scan(p,&scan);
	*cookie=(int64_t)p->scan_cookie;
	/* Set before the lock lets the scan work run. */
	if(started)hw_to_local(hw)->scan_due=timer_read_milliseconds()+60000;
	mutex_unlock(&p->lock);
	return started;
}

/* A hidden SSID joins too, then still runs the one scan that probes for it. */
static bool scan_joins_running_scan(bool hidden){
	efi_wifi_state*state=efi_provider_state(domain,EFI_PROVIDER_WIFI);
	efi_80211_get_networks_token*token=at(OFF_TOKEN);
	int64_t cookie=0;
	if(!state||!wait_idle(state)||!scan_idle()||!start_held_scan(&cookie))return false;
	unsigned joins=__atomic_load_n(&efi_wifi_test_scan_joins,__ATOMIC_ACQUIRE);
	uintn_t event=start_scan(hidden);
	if(!event){
		release_scan();
		return false;
	}
	selftest_wait_while(__atomic_load_n(&efi_wifi_test_scan_joins,__ATOMIC_ACQUIRE)==joins&&
		__atomic_load_n(&token->status,__ATOMIC_ACQUIRE)==EFI_NOT_READY){
		task_yield();
	}
	bool pending=__atomic_load_n(&token->status,__ATOMIC_ACQUIRE)==EFI_NOT_READY;
	release_scan();
	bool found=scan_found_peer(state,event);
	return pending&&found&&(int64_t)hw->wiphy->scan_cookie==cookie+(hidden?1:0);
}

static bool stale_scan_done_ignored(void){
	efi_wifi_state*state=efi_provider_state(domain,EFI_PROVIDER_WIFI);
	efi_80211_get_networks_token*token=at(OFF_TOKEN);
	int64_t first=0,second=0;
	bool cancelled=cancel_running_scan(state,&first);
	release_scan();
	if(!cancelled||!scan_idle())return false;
	unsigned stale=__atomic_load_n(&efi_wifi_test_stale_scan_events,__ATOMIC_ACQUIRE);
	uintn_t event=start_scan(false);
	if(!event)return false;
	bool held=hold_scan(&second)&&second!=first;
	selftest_wait_while(__atomic_load_n(&efi_wifi_test_stale_scan_events,__ATOMIC_ACQUIRE)==stale&&
		__atomic_load_n(&token->status,__ATOMIC_ACQUIRE)==EFI_NOT_READY){
		task_yield();
	}
	bool pending=__atomic_load_n(&token->status,__ATOMIC_ACQUIRE)==EFI_NOT_READY;
	release_scan();
	bool found=scan_found_peer(state,event);
	return held&&pending&&found;
}

#ifdef CONFIG_FULL_SELFTEST
static bool scan_tracker_survives_removal(void)
{
	struct ieee80211_hw *fixture = NULL;
	struct cfg80211_scan_tracker *tracker = NULL, *wrong = NULL;
	ipcbus_kconn *bus = NULL, *other = NULL;
	ipcbus_writer writer;
	const void *request = NULL;
	size_t request_size = 0, reply_size = 0;
	uint64_t reply[16], instance = 0, cookie = 0;
	int status = 0;
	bool ok = false;
	char path[64];

	/* The case claims this station itself: keep the suite's Runtime from taking it. */
	efi_provider_discovery_stop(domain);
	fixture = mac80211_hwsim_create((uint8_t[]){2, 0, 0, 0, 0, 3});
	if (!fixture) goto out;
	size_t path_size = strlen(fixture->wiphy->wdev->path) + 1;
	if (path_size > sizeof(path)) goto out;
	memcpy(path, fixture->wiphy->wdev->path, path_size);
	if (ipcbus_kconn_create(65536, &bus) || ipcbus_kconn_create(65536, &other)) goto out;
	int claim=ipcbus_kconn_call(bus, path, "Claim", NULL, 0, reply, sizeof(reply),
		&reply_size, &status, 2000);
	if (claim || status) goto out;
	if (cfg80211_scan_tracker_get(path, other, &wrong) != ENODEV || wrong) goto out;
	if (cfg80211_scan_tracker_get(path, bus, &tracker)) goto out;
	instance = cfg80211_scan_tracker_instance(tracker);
	ieee80211_test_hold_hardware_scan(fixture);
	ipcbus_writer_init(&writer, NULL, 0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer, "instance");
	ipcbus_write_int(&writer, instance);
	ipcbus_write_map_end(&writer);
	int call = ipcbus_writer_finish(&writer, &request, &request_size);
	if (!call) call = ipcbus_kconn_call(bus, path, "Scan", request, request_size,
		reply, sizeof(reply), &reply_size, &status, 2000);
	ipcbus_writer_fini(&writer);
	int64_t value;
	if (call || status || !ipcbus_view_int(ipcbus_view_root(reply, reply_size, NULL), &value) || value <= 0)
		goto out;
	cookie = (uint64_t)value;
	if (cfg80211_scan_tracker_started(tracker) != cookie || cfg80211_scan_tracker_completed(tracker, cookie))
		goto out;
	ieee80211_scan_completed(fixture, cookie, true);
	ieee80211_flush_queues(fixture);
	if (!cfg80211_scan_tracker_completed(tracker, cookie)) goto out;
	mac80211_hwsim_destroy(fixture);
	fixture = NULL;
	ok = cfg80211_scan_tracker_instance(tracker) == instance &&
		cfg80211_scan_tracker_completed(tracker, cookie);
out:
	if (fixture && cookie) {
		ieee80211_scan_completed(fixture, cookie, true);
		ieee80211_flush_queues(fixture);
	}
	if (fixture) mac80211_hwsim_destroy(fixture);
	ieee80211_test_hold_hardware_scan(NULL);
	if (bus) ipcbus_kconn_destroy(bus);
	if (other) ipcbus_kconn_destroy(other);
	cfg80211_scan_tracker_put(wrong);
	cfg80211_scan_tracker_put(tracker);
	if (efi_provider_discovery_start(domain)) ok = false;
	return ok;
}

static bool active_scan_survives_device_removal(void)
{
	efi_domain *saved_domain = domain;
	uintn_t saved_scratch = scratch, saved_wifi = wifi, saved_controller = wifi_controller;
	uintn_t saved_supplicant = supplicant, saved_adapter = adapter, event = 0;
	struct ieee80211_hw *fixture = NULL;
	efi_wifi_state *state = NULL;
	efi_80211_get_networks_token *token = NULL;
	uint64_t cookie = 0;
	bool started = false, held = false, destroyed = false, result = false;

	domain = efi_domain_create(10, EFI_EXECUTION_EL0);
	wifi = wifi_controller = supplicant = adapter = scratch = 0;
	if (!domain || efi_execution_tables_create(domain)) goto out;
	state = efi_provider_state(domain, EFI_PROVIDER_WIFI);
	if (!state) goto out;
	task *owner = task_current();
	if (owner && state->owner != owner) {
		if (state->owner) task_put(state->owner);
		state->owner = task_get(owner);
	}
	fixture = mac80211_hwsim_create((uint8_t[]){2, 0, 0, 0, 0, 9});
	if (!fixture || !wait_wifi_protocols() ||
		efi_domain_allocate_owned(domain, efi_bs_data, SCRATCH_PAGES, VM_READ | VM_WRITE, &scratch)) goto out;
	event = make_event();
	if (!event) goto out;
	token = at(OFF_TOKEN);
	memzero(token, sizeof(*token));
	token->event = (efi_event)event;
	token->status = EFI_NOT_READY;
	ieee80211_test_hold_hardware_scan(fixture);
	efi_wifi_test_hold_scan_drain(true);
	efi_wifi_test_fail_scan_reply();
	uint64_t args[2] = {wifi, scratch + OFF_TOKEN};
	if (invoke(EFI_WIFI_GET_NETWORKS, args) != EFI_SUCCESS) goto out;
	started = true;
	selftest_wait_loop("scan drain reaches removal barrier") {
		mutex_lock_uninterruptible(&state->lock);
		bool busy = state->operation_count != 0;
		mutex_unlock(&state->lock);
		if (!busy || efi_wifi_test_scan_drain_held()) {
			held = busy && token->status == EFI_NOT_READY && !signaled(event);
			break;
		}
		task_yield();
	}
	mutex_lock_uninterruptible(&fixture->wiphy->lock);
	if (fixture->wiphy->scanning) cookie = fixture->wiphy->scan_cookie;
	mutex_unlock(&fixture->wiphy->lock);
	if (!held || !cookie) goto out;
	cfg80211_test_drop_scan_event(fixture->wiphy);
	ieee80211_scan_completed(fixture, cookie, true);
	ieee80211_flush_queues(fixture);
	cfg80211_test_drop_scan_event(NULL);
	ieee80211_test_hold_hardware_scan(NULL);
	mac80211_hwsim_destroy(fixture);
	fixture = NULL;
	destroyed = true;
	if (token->status != EFI_NOT_READY || signaled(event)) goto out;
	efi_wifi_test_hold_scan_drain(false);
	if (!wait_idle(state)) goto out;
	result = signaled(event) && (token->status == EFI_DEVICE_ERROR || token->status == EFI_ABORTED);
out:
	cfg80211_test_drop_scan_event(NULL);
	if (fixture && cookie) {
		ieee80211_scan_completed(fixture, cookie, true);
		ieee80211_flush_queues(fixture);
	}
	ieee80211_test_hold_hardware_scan(NULL);
	efi_wifi_test_hold_scan_drain(false);
	if (started && state) (void)wait_idle(state);
	if (event) (void)efi_event_close(domain, event);
	if (domain) {
		if (efi_domain_destroy(domain)) result = false;
		efi_domain_unref(domain);
	}
	if (fixture) mac80211_hwsim_destroy(fixture);
	domain = saved_domain;
	scratch = saved_scratch; wifi = saved_wifi; wifi_controller = saved_controller;
	supplicant = saved_supplicant; adapter = saved_adapter;
	return result && held && destroyed;
}

static bool failed_scan_reply_retains_token(void)
{
	efi_wifi_state *state = efi_provider_state(domain, EFI_PROVIDER_WIFI);
	efi_80211_get_networks_token *token = at(OFF_TOKEN);
	struct wiphy *wiphy = hw->wiphy;
	uintn_t event = make_event();
	uint64_t cookie = 0;
	bool retained = false;

	if (!event || !state || !wait_idle(state)) return false;
	ieee80211_test_hold_hardware_scan(hw);
	efi_wifi_test_fail_scan_reply();
	memzero(token, sizeof(*token));
	token->event = (efi_event)event;
	token->status = EFI_NOT_READY;
	uint64_t args[2] = {wifi, scratch + OFF_TOKEN};
	if (invoke(EFI_WIFI_GET_NETWORKS, args) != EFI_SUCCESS) goto out;
	selftest_wait_loop("failed scan reply is drained") {
		mutex_lock_uninterruptible(&state->lock);
		bool busy = state->operation_count != 0;
		mutex_unlock(&state->lock);
		if (!busy || ieee80211_test_hardware_scan_cancelled()) {
			retained = busy && token->status == EFI_NOT_READY;
			break;
		}
		task_yield();
	}
	mutex_lock_uninterruptible(&wiphy->lock);
	if (wiphy->scanning) cookie = wiphy->scan_cookie;
	mutex_unlock(&wiphy->lock);
	if (cookie) {
		ieee80211_scan_completed(hw, cookie, true);
		selftest_wait_loop("failed reply scan finishes") {
			mutex_lock_uninterruptible(&wiphy->lock);
			bool scanning = wiphy->scanning;
			mutex_unlock(&wiphy->lock);
			if (!scanning) break;
			task_yield();
		}
	}
	(void)wait_idle(state);
out:
	ieee80211_test_hold_hardware_scan(NULL);
	(void)efi_event_close(domain, event);
	return retained && cookie && token->status == EFI_DEVICE_ERROR;
}

static bool failed_scan_cancel_retains_token(void)
{
	efi_wifi_state *state = efi_provider_state(domain, EFI_PROVIDER_WIFI);
	efi_80211_get_networks_token *token = at(OFF_TOKEN);
	struct wiphy *wiphy = hw->wiphy;
	uintn_t event = make_event();
	uint64_t cookie = 0;
	bool retained = false, completed_without_event = false;

	if (!event || !state || !wait_idle(state)) return false;
	ieee80211_test_hold_hardware_scan(hw);
	efi_wifi_test_fail_scan_cancel(true);
	memzero(token, sizeof(*token));
	token->event = (efi_event)event;
	token->status = EFI_NOT_READY;
	uint64_t args[2] = {wifi, scratch + OFF_TOKEN};
	if (invoke(EFI_WIFI_GET_NETWORKS, args) != EFI_SUCCESS) goto out;
	selftest_wait_loop("controlled hardware scan starts") {
		mutex_lock_uninterruptible(&wiphy->lock);
		if (wiphy->scanning) cookie = wiphy->scan_cookie;
		mutex_unlock(&wiphy->lock);
		if (cookie) break;
		task_yield();
	}
	(void)efi_event_close(domain, event);
	event = 0;
	selftest_wait_loop("scan cancel fails or retries") {
		mutex_lock_uninterruptible(&state->lock);
		bool busy = state->operation_count != 0;
		mutex_unlock(&state->lock);
		if (!busy || efi_wifi_test_scan_cancel_attempts() >= 2) {
			retained = busy && token->status == EFI_NOT_READY;
			break;
		}
		task_yield();
	}
out:
	if (cookie) {
		cfg80211_test_drop_scan_event(wiphy);
		ieee80211_scan_completed(hw, cookie, true);
		selftest_wait_loop("controlled hardware scan finishes") {
			mutex_lock_uninterruptible(&wiphy->lock);
			bool scanning = wiphy->scanning;
			mutex_unlock(&wiphy->lock);
			if (!scanning) break;
			task_yield();
		}
		unsigned attempts = efi_wifi_test_scan_cancel_attempts();
		selftest_wait_loop("lost scan event is resolved") {
			mutex_lock_uninterruptible(&state->lock);
			bool busy = state->operation_count != 0;
			mutex_unlock(&state->lock);
			if (!busy || efi_wifi_test_scan_cancel_attempts() >= attempts + 2) {
				completed_without_event = !busy;
				break;
			}
			task_yield();
		}
	}
	efi_wifi_test_fail_scan_cancel(false);
	cfg80211_test_drop_scan_event(NULL);
	if (cookie) (void)wait_idle(state);
	ieee80211_test_hold_hardware_scan(NULL);
	if (event) (void)efi_event_close(domain, event);
	return retained && completed_without_event;
}

static bool failed_scan_cancel_times_out(void)
{
	efi_wifi_state*state=efi_provider_state(domain,EFI_PROVIDER_WIFI);
	efi_80211_get_networks_token*token=at(OFF_TOKEN);
	struct wiphy*wiphy=hw->wiphy;
	uintn_t event=make_event();
	uint64_t cookie=0;
	bool timed_out=false,scan_stopped=false;
	if(!event||!state||!wait_idle(state))return false;
	ieee80211_test_hold_hardware_scan(hw);
	efi_wifi_test_fail_scan_cancel(true);
	memzero(token,sizeof(*token));
	token->event=(efi_event)event;
	token->status=EFI_NOT_READY;
	uint64_t args[2]={wifi,scratch+OFF_TOKEN};
	if(invoke(EFI_WIFI_GET_NETWORKS,args)!=EFI_SUCCESS)goto out;
	selftest_wait_loop("uncancellable hardware scan starts"){
		mutex_lock_uninterruptible(&wiphy->lock);
		if(wiphy->scanning)cookie=wiphy->scan_cookie;
		mutex_unlock(&wiphy->lock);
		if(cookie)break;
		task_yield();
	}
	selftest_wait_loop("failed scan cancellation reaches its deadline"){
		mutex_lock_uninterruptible(&state->lock);
		bool busy=state->operation_count!=0;
		mutex_unlock(&state->lock);
		if(!busy){
			timed_out=token->status==EFI_TIMEOUT&&signaled(event)&&
				efi_wifi_test_scan_cancel_attempts()>0;
			break;
		}
		task_yield();
	}
out:
	efi_wifi_test_fail_scan_cancel(false);
	ieee80211_test_hold_hardware_scan(NULL);
	if(cookie){
		ieee80211_scan_completed(hw,cookie,true);
		selftest_wait_loop("timed-out hardware scan is completed for cleanup"){
			mutex_lock_uninterruptible(&wiphy->lock);
			bool scanning=wiphy->scanning;
			mutex_unlock(&wiphy->lock);
			if(!scanning){scan_stopped=true;break;}
			task_yield();
		}
	}
	cfg80211_test_drop_scan_event(NULL);
	(void)wait_idle(state);
	(void)efi_event_close(domain,event);
	return timed_out&&scan_stopped&&cookie;
}

static bool cancelled_hardware_scan_waits_for_completion(void)
{
	efi_domain *saved_domain = domain;
	uintn_t saved_scratch = scratch, saved_wifi = wifi, saved_controller = wifi_controller;
	uintn_t saved_supplicant = supplicant, saved_adapter = adapter;
	struct ieee80211_hw *saved_hw = hw, *fixture = NULL;
	efi_wifi_state *state = NULL;
	efi_80211_get_networks_token *token = NULL;
	struct wiphy *wiphy = NULL;
	uintn_t event = 0;
	uint64_t cookie = 0;
	bool pending = false, reset_safe = false, identity_safe = false, removal_safe = false;
	bool stop_safe = false, late_cookie_safe = false, reopened = false;
	bool result = false, started = false;

	/* A station has one owner: keep the suite's Runtime from claiming this one. */
	efi_provider_discovery_stop(saved_domain);
	domain = efi_domain_create(10, EFI_EXECUTION_EL0);
	wifi = wifi_controller = supplicant = adapter = scratch = 0;
	hw = NULL;
	if (!domain || efi_execution_tables_create(domain)) goto out;
	state = efi_provider_state(domain, EFI_PROVIDER_WIFI);
	if (!state) goto out;
	task *owner = task_current();
	if (owner && state->owner != owner) {
		if (state->owner) task_put(state->owner);
		state->owner = task_get(owner);
	}
	fixture = mac80211_hwsim_create((uint8_t[]){2, 0, 0, 0, 0, 0x17});
	hw = fixture;
	/* The netdev event precedes the wiphy publication: ask again now that both exist. */
	if (!fixture || efi_providers_refresh(domain) || !wait_wifi_protocols() ||
		efi_domain_allocate_owned(domain, efi_bs_data, SCRATCH_PAGES, VM_READ | VM_WRITE, &scratch))
		goto out;
	state = efi_provider_state(domain, EFI_PROVIDER_WIFI);
	token = at(OFF_TOKEN);
	wiphy = fixture->wiphy;
	event = make_event();
	if (!event || !state || !wait_idle(state)) goto out;
	ieee80211_test_hold_hardware_scan(fixture);
	memzero(token, sizeof(*token));
	token->event = (efi_event)event;
	token->status = EFI_NOT_READY;
	uint64_t args[2] = {wifi, scratch + OFF_TOKEN};
	if (invoke(EFI_WIFI_GET_NETWORKS, args) != EFI_SUCCESS) goto out;
	started = true;
	selftest_wait_loop("controlled hardware scan starts") {
		mutex_lock_uninterruptible(&wiphy->lock);
		if (wiphy->scanning) cookie = wiphy->scan_cookie;
		mutex_unlock(&wiphy->lock);
		if (cookie) break;
		task_yield();
	}
	efi_wifi_station *station = state->stations ?
		container_of(list_first(state->stations), efi_wifi_station, node) : NULL;
	ipcbus_writer writer;
	const void *request = NULL;
	size_t request_size = 0, reply_size = 0;
	uint64_t reply[16];
	int status = 0, call_status = EINVAL;
	ipcbus_writer_init(&writer, NULL, 0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer, "cookie");
	ipcbus_write_int(&writer, cookie);
	ipcbus_write_key(&writer, "instance");
	ipcbus_write_int(&writer, station ? cfg80211_scan_tracker_instance(station->scan_tracker) + 1 : 0);
	ipcbus_write_map_end(&writer);
	if (station && !ipcbus_writer_finish(&writer, &request, &request_size))
		call_status = ipcbus_kconn_call(station->bus, station->path, "CancelScan", request,
			request_size, reply, sizeof(reply), &reply_size, &status, 2000);
	identity_safe = !call_status && status == -ENODEV && !ieee80211_test_hardware_scan_cancelled();
	ipcbus_writer_fini(&writer);
	ipcbus_writer_init(&writer, NULL, 0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer, "cookie");
	ipcbus_write_int(&writer, cookie);
	ipcbus_write_key(&writer, "instance");
	ipcbus_write_int(&writer, station ? cfg80211_scan_tracker_instance(station->scan_tracker) : 0);
	ipcbus_write_map_end(&writer);
	status = 0; call_status = EINVAL;
	mutex_lock_uninterruptible(&wiphy->lock);
	wiphy->closing = true;
	mutex_unlock(&wiphy->lock);
	if (station && !ipcbus_writer_finish(&writer, &request, &request_size))
		call_status = ipcbus_kconn_call(station->bus, station->path, "CancelScan", request,
			request_size, reply, sizeof(reply), &reply_size, &status, 2000);
	reset_safe = !call_status && status == -EINPROGRESS && !ieee80211_test_hardware_scan_cancelled();
	mutex_lock_uninterruptible(&wiphy->lock);
	wiphy->closing = false;
	mutex_unlock(&wiphy->lock);
	ipcbus_writer_fini(&writer);
	net_device *netdev = wiphy->wdev->netdev;
	int down_status = netdev_set_up(netdev, false);
	if (!down_status) {
		selftest_wait_loop("hardware scan stop reaches its bounded completion") {
			mutex_lock_uninterruptible(&wiphy->lock);
			bool scanning = wiphy->scanning;
			mutex_unlock(&wiphy->lock);
			mutex_lock_uninterruptible(&state->lock);
			bool busy = state->operation_count != 0;
			mutex_unlock(&state->lock);
			if (!scanning && !busy) {
				/* The station stays: ScanDone reports the abort as a failed scan. */
				stop_safe = token->status == EFI_DEVICE_ERROR && signaled(event) &&
					ieee80211_test_hardware_scan_cancelled();
				break;
			}
			task_yield();
		}
	}
	mutex_lock_uninterruptible(&wiphy->lock);
	pending = wiphy->scanning;
	mutex_unlock(&wiphy->lock);
	mutex_lock_uninterruptible(&state->lock);
	pending = pending || state->operation_count != 0 || token->status == EFI_NOT_READY;
	mutex_unlock(&state->lock);
	efi_status stopped_status = token->status;
	ieee80211_scan_completed(fixture, cookie + 1, true);
	ieee80211_scan_completed(fixture, cookie, true);
	mutex_lock_uninterruptible(&wiphy->lock);
	bool rescanning = wiphy->scanning;
	mutex_unlock(&wiphy->lock);
	late_cookie_safe = token->status == stopped_status && !rescanning;
	int reopen = netdev_set_up(netdev, true);
	reopened = !reopen && has_bit(netdev->flags, NETDEV_F_UP);
	ieee80211_test_hold_hardware_scan(NULL);
	int unregister_status = mac80211_hwsim_destroy(fixture);
	removal_safe = unregister_status == 0;
	if (!unregister_status) fixture = NULL;
	result = identity_safe && reset_safe && stop_safe && late_cookie_safe && reopened &&
		removal_safe && !pending;
out:
	if (fixture && cookie) {
		ieee80211_scan_completed(fixture, cookie, true);
		ieee80211_flush_queues(fixture);
	}
	ieee80211_test_hold_hardware_scan(NULL);
	if (started && state) (void)wait_idle(state);
	if (event && domain) (void)efi_event_close(domain, event);
	if (domain) {
		if (efi_domain_destroy(domain)) result = false;
		efi_domain_unref(domain);
	}
	if (fixture) mac80211_hwsim_destroy(fixture);
	domain = saved_domain;
	scratch = saved_scratch; wifi = saved_wifi; wifi_controller = saved_controller;
	supplicant = saved_supplicant; adapter = saved_adapter; hw = saved_hw;
	if (efi_provider_discovery_start(domain)) result = false;
	return result;
}

static bool cancelled_scan_stops_backend(void)
{
	efi_wifi_state *state = efi_provider_state(domain, EFI_PROVIDER_WIFI);
	efi_80211_get_networks_token *token = at(OFF_TOKEN);
	struct wiphy *wiphy = hw->wiphy;
	uintn_t event = make_event();
	uint64_t cookie = 0;
	bool stopped;

	if (!event || !state || !wait_idle(state))
		return false;
	ieee80211_test_hold_scan(hw);
	memzero(token, sizeof(*token));
	token->event = (efi_event)event;
	token->status = EFI_NOT_READY;
	uint64_t args[2] = {wifi, scratch + OFF_TOKEN};

	if (invoke(EFI_WIFI_GET_NETWORKS, args) != EFI_SUCCESS) {
		ieee80211_test_hold_scan(NULL);
		(void)efi_event_close(domain, event);
		return false;
	}
	selftest_wait_loop("controlled backend scan starts") {
		mutex_lock_uninterruptible(&wiphy->lock);
		if (wiphy->scanning)
			cookie = wiphy->scan_cookie;
		mutex_unlock(&wiphy->lock);
		if (cookie)
			break;
		task_yield();
	}
	(void)efi_event_close(domain, event);
	(void)wait_idle(state);
	mutex_lock_uninterruptible(&wiphy->lock);
	stopped = !wiphy->scanning;
	if (wiphy->scanning)
		wiphy->ops->abort_scan(wiphy);
	mutex_unlock(&wiphy->lock);
	ieee80211_test_hold_scan(NULL);
	ieee80211_scan_completed(hw, cookie, false);
	return stopped && token->status == EFI_ABORTED;
}
#endif

static int wifi_selftest(void){
#ifdef CONFIG_FULL_SELFTEST
	bool run_removal = false;
#endif
	efi_domain**paused_domains=NULL;
	size_t paused_count=0;

	passed=failed=0;
	domain=NULL;
	hw=NULL;
	efi_wifi_peer=NULL;
	check(retire_default_runtime(),"no earlier Runtime keeps WiFi discovery running");
	paused_domains=pause_discovery(&paused_count);
	if(!check(create_peer(false,false),"create a plain hwsim access point fixture"))goto out;
	if(!check((domain=efi_domain_create(10,EFI_EXECUTION_EL0))!=NULL,"create an EFI Runtime for wireless protocols"))goto out;
	if(!check(!efi_execution_tables_create(domain),"publish the EFI wireless protocols"))goto out;
	if(!check((hw=mac80211_hwsim_create(station))!=NULL,"create an hwsim wireless station"))goto out;
	efi_wifi_state*wifi_state=efi_provider_state(domain,EFI_PROVIDER_WIFI);
	task*owner=task_current();
	if(wifi_state&&owner&&wifi_state->owner!=owner){
		if(wifi_state->owner)task_put(wifi_state->owner);
		wifi_state->owner=task_get(owner);
	}
	(void)wait_wifi_protocols();
	check(wifi,"the hwsim station exposes EFI WiFi2 on a controller handle");
	check(supplicant,"the same controller exposes the credential-only EFI Supplicant");
	check(adapter,"the station exposes AdapterInformation for wireless link state");
	if(!wifi||!supplicant||!adapter)goto out;
	uintn_t interface;
	check(
		!efi_protocol_lookup(
			domain,wifi_controller,&gEfiWiFi2ProtocolGuid,&interface
		)&&interface==wifi&&!efi_protocol_lookup(
			domain,wifi_controller,&gEfiSupplicantProtocolGuid,&interface
		)&&interface==supplicant&&!efi_protocol_lookup(
			domain,wifi_controller,&gEfiAdapterInformationProtocolGuid,&interface
		)&&interface==adapter,
		"WiFi2 Supplicant and AdapterInformation share one controller handle"
	);
	if(!check(
		!efi_domain_allocate_owned(domain,efi_bs_data,SCRATCH_PAGES,VM_READ|VM_WRITE,&scratch),
		"allocate token and network scratch memory"
	))goto out;
	memzero(at(OFF_TOKEN),SCRATCH_PAGES*PAGE_SIZE);
	check(secret_scrubbing(),"operation and credential cleanup zero every secret byte");
	check(
		supplicant_typed_sizes(),
		"Supplicant SetData enforces typed sizes and rejects ignored settings"
	);
	check(
		zero_length_information_elements_are_valid(),
		"zero-length information elements at every stream position are accepted"
	);
	check(truncated_information_element_rejected(),"truncated information elements are malformed");
	check(oversized_rsn_counts_rejected(),"oversized RSN suite counts are rejected");
	check(unsupported_rsn_is_not_open(),"unsupported RSN security is distinct from an open network");
	check(
		cancellation_contracts(),
		"closed events, station/image removal and user unmapping invalidate operation lifetimes"
	);
	check(privilege_checks_fail_closed(),"WiFi association and credential changes require NET_ADMIN");
	check(pae_state_unsupported(),"Supplicant does not return a link-state byte as PAE state");
	check(
		link_state_size_write_rejected(),
		"Supplicant rejects an unwritable link-state size output"
	);
	check(
		truncated_scan_token_rejected(),
		"GetNetworks rejects a token whose writable extent crosses an unmapped page"
	);
	check(misaligned_scan_token_rejected(),"GetNetworks rejects a token without EFI status alignment");
	unsigned invalid_ranges=variable_ranges_rejected();
	check(invalid_ranges&1,"ConnectNetwork rejects an AKM list that crosses an unmapped page");
	check(invalid_ranges&2,"ConnectNetwork rejects a cipher list that crosses an unmapped page");
	check(invalid_ranges&4,"GetNetworks rejects a truncated variable-length SSID list");
	if(!check(supplicant_lists(),"Supplicant exports the supported WPA2 and WPA3 AKM suites"))goto out;
	if(!check(supplicant_binding(),"Supplicant service binding creates and destroys a child"))goto out;
	check(supplicant_destroy_child_statuses(),
		"WiFi DestroyChild classifies invalid and unrelated handles");
	check(supplicant_borrowed_child(), "Supplicant honors borrowed child handles");
	check(child_backing_aliases_rejected(),
		"Supplicant child backing rejects same-handle and cross-handle aliases");
	check(
		child_uninstall_failure_retains_owner(),
		"busy child uninstall preserves its owner and permits a later retry"
	);
	check(
		child_uninstall_allocation_failure_retains_owner(),
		"uninstall allocation failure releases child and handle pages exactly once"
	);
	check(
		child_method_removal_lifetime(),
		"a running Supplicant child method retains its backing through removal"
	);
	if(!check(media_type(),"AdapterInformation reports wireless media type"))goto out;
	if(!check(media_state(EFI_NO_MEDIA),"AdapterInformation starts with no media"))goto out;
	if(!check(
		get_networks(false),"scan reports an open hwsim network and signals its token event"
	))goto out;
	check(
		completion_rejects_unwritable_token_fields(),
		"scan and connect publish results before status without signaling partial tokens"
	);
	if(!check(
		scan_status_failure_preserves_result(),
		"an unwritable Status leaves the real scan result valid and unsignaled"
	))goto out;
	if(!check(connect_network(0,10,true,NULL),"open network connect completes"))goto out;
	if(!check(link_is(ieee80211_authenticated_associated),"link state reports an authorized association"))goto out;
	if(!check(disconnect_network(),"open network disconnect completes"))goto out;

	wireless_peer_destroy(efi_wifi_peer);
	efi_wifi_peer=NULL;
	if(!check(create_peer(true,false),"recreate the access point as WPA2-PSK"))goto out;
	if(!check(
		get_networks(true),"scan preserves WPA2 suites instead of reporting the network as open"
	))goto out;
	if(!check(set_credential("password"),"Supplicant stores the target SSID and passphrase"))goto out;
	uint8_t type=efi_supplicant_80211_pmk;
	uint64_t getargs[4]={supplicant,type,scratch+OFF_DATA+0x300,scratch+OFF_DATA+0x340};
	*(uintn_t*)at(OFF_DATA+0x340)=64;
	check(invoke(EFI_WIFI_SUPPLICANT_GET,getargs),"Supplicant never exports a PMK");
	uint64_t buildargs[5]={supplicant,scratch+OFF_DATA,4,scratch+OFF_DATA+0x100,scratch+OFF_DATA+0x340};
	check(invoke(EFI_WIFI_SUPPLICANT_BUILD,buildargs),"Supplicant never runs EAPOL");
	uint64_t processargs[4]={supplicant,0,0,efi_supplicant_decrypt};
	check(invoke(EFI_WIFI_SUPPLICANT_PROCESS,processargs),"Supplicant never processes EAPOL");
	if(!check(connect_network(2,10,true,NULL),"WPA2-PSK connect completes"))goto out;
	if(!check(media_state(EFI_SUCCESS),"AdapterInformation reports connected media"))goto out;
	if(!check(disconnect_network(),"WPA2 disconnect completes"))goto out;
	if(!check(media_state(EFI_NO_MEDIA),"AdapterInformation reports disconnected media"))goto out;
	if(!check(set_credential("wrongpass"),"Supplicant stores a wrong passphrase"))goto out;
	efi_80211_connect_network_result_code code=connect_success;
	if(!check(connect_network(2,25,false,&code),"wrong passphrase fails with ConnectFailedReasonUnspecified"))goto out;
	check(code==connect_failed_reason_unspecified,"wrong passphrase result code is unspecified");
	if(!check(set_credential("password"),"Supplicant restores the correct passphrase"))goto out;
	efi_wifi_state*state=efi_provider_state(domain,EFI_PROVIDER_WIFI);
	efi_wifi_station*wifi_station=state&&state->stations?
		container_of(list_first(state->stations),efi_wifi_station,node):NULL;
	check(
		wifi_station&&wifi_station->credential.passphrase[8]==0,
		"replacing a passphrase with a shorter value erases the old tail"
	);
	if(!check(connect_network(2,10,true,NULL),"WPA2 reconnects with the right passphrase"))goto out;
	if(!check(disconnect_network(),"WPA2 second disconnect completes"))goto out;

	wireless_peer_destroy(efi_wifi_peer);
	efi_wifi_peer=NULL;
	if(!check(create_peer(true,true),"recreate the access point as WPA3-SAE"))goto out;
	if(!check(set_credential("password"),"Supplicant stores the SAE passphrase"))goto out;
	if(!check(connect_network(8,20,true,NULL),"WPA3-SAE connect completes"))goto out;
	if(!check(disconnect_network(),"WPA3-SAE disconnect completes"))goto out;
#ifdef CONFIG_FULL_SELFTEST
	check(scan_tracker_survives_removal(), "scan completion survives device removal");
	check(failed_scan_reply_retains_token(), "failed scan reply retains the token");
	check(failed_scan_cancel_retains_token(), "failed scan cancel retains the token");
	check(failed_scan_cancel_times_out(),
		"failed scan cancellation ends with an explicit timeout");
	check(cancelled_hardware_scan_waits_for_completion(), "cancelled hardware scan waits for firmware completion");
	check(cancelled_scan_stops_backend(), "cancelled scan stops its held backend");
#endif
	check(
		cancelled_scan_releases_resources(WIFI_CANCEL_EVENT),
		"closing an in-flight scan releases its token, event, station and operation"
	);
	check(
		cancelled_scan_releases_resources(WIFI_CANCEL_IMAGE),
		"image removal cancels a scan and releases its token, event and station"
	);
	check(
		cancelled_scan_releases_resources(WIFI_CANCEL_STATION),
		"wireless station removal cancels a scan and releases its resources"
	);
	check(
		cancelled_scan_releases_resources(WIFI_CANCEL_BUFFER),
		"unmapping a scan token releases its page pin without signaling incomplete status"
	);
	check(scan_joins_running_scan(false),"a scan request joins a scan already running on the station");
	check(scan_joins_running_scan(true),"a hidden SSID scan joins a running scan and then probes on its own");
	check(stale_scan_done_ignored(),"a cancelled scan's late ScanDone does not complete the next scan");
	check(child_removal_race(),"concurrent child create/destroy survives runtime station removal");
	/* The race quiesced the provider as a Runtime teardown does; the cases below need it back. */
	__atomic_store_n(&state->stopping,false,__ATOMIC_RELEASE);
	check(!efi_providers_refresh(domain),"wireless discovery recreates a station after the removal race");
	(void)wait_wifi_protocols();
	check(station_removal_aliases_rejected(true,false,false),
		"station teardown keeps the parent interface callable through a live alias");
	check(!efi_providers_refresh(domain),
		"refresh Wi-Fi provider before the combined alias case");
	(void)wait_wifi_protocols();
	check(station_removal_aliases_rejected(true,true,true),
		"station teardown retains parent, stub and child interfaces while aliased");
	int refresh=efi_providers_refresh(domain);
	if(refresh)log_error("Wi-Fi provider refresh returned %d",refresh);
	check(!refresh,
		"wireless discovery recreates a station after alias teardown");
	(void)wait_wifi_protocols();
	check(station_two_child_aliases_rejected(),
		"station teardown retains stubs until two retained child handles are gone");
	refresh=efi_providers_refresh(domain);
	if(refresh)log_error("Wi-Fi provider refresh returned %d",refresh);
	check(!refresh,"wireless discovery recreates a station after two-child teardown");
	(void)wait_wifi_protocols();
	borrowed_for_removal = supplicant_borrowed_for_removal();
	check(borrowed_for_removal != 0, "prepare a borrowed Supplicant child for station removal");
	check(child_removal_race(),"concurrent child create/destroy survives runtime station removal");
	if (borrowed_for_removal) {
		uintn_t retained = 0;

		check(efi_protocol_lookup(domain, borrowed_for_removal, &borrowed_wifi_guid,
			&retained) == EFI_SUCCESS && retained == scratch,
			"station removal preserves unrelated protocols on a borrowed child");
		uintn_t replacement=0;
		check(efi_protocol_lookup(domain, borrowed_for_removal,
			&gEfiSupplicantProtocolGuid,&replacement)==EFI_SUCCESS&&
			replacement==borrowed_for_removal_replacement&&
			efi_domain_protect_owned(domain,borrowed_for_removal_backing,1,
				efi_bs_data,VM_READ|VM_WRITE)==EFI_SUCCESS,
			"station removal retains a replaced child interface and its backing");
		efi_protocol_remove_handle(domain, borrowed_for_removal);
	}
	/* Last: these release the suite's Runtime, which the cases above use. */
	check(second_runtime_waits_for_owner(),"a second Runtime neither steals nor starves the station's owner");
	check(waiting_runtime_takes_over_failed_start(),"a failed start releases the station to a waiting Runtime");
	check(failing_runtimes_settle(),"two Runtimes that fail every start do not kick each other forever");
#ifdef CONFIG_FULL_SELFTEST
	run_removal = true;
#endif
out:
	if(domain){
		check(!efi_domain_destroy(domain),"destroy the WiFi Runtime with every station released");
		efi_domain_unref(domain);
	}
	if(hw)mac80211_hwsim_destroy(hw);
	if(efi_wifi_peer)wireless_peer_destroy(efi_wifi_peer);
	resume_discovery(paused_domains,paused_count);
#ifdef CONFIG_FULL_SELFTEST
	domain = NULL;
	hw = NULL;
	if (run_removal)
		check(active_scan_survives_device_removal(), "active scan drains after its device is destroyed");
#endif
	log_info("EFI WiFi self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_wifi,"efi-wifi","standard WiFi2, Supplicant and wireless AdapterInformation",wifi_selftest,0);
