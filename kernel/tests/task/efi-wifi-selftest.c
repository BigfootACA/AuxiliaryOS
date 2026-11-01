/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-wifi-test"
#include"../../uefi/execution/execution-private.h"
#include"../../uefi/domain/event-private.h"
#include"../../uefi/providers/wifi/wifi-private.h"
#include"../network/wireless-peer.h"
#include<kernel/tests/selftest.h>
#include<kernel/time/timer.h>
#include<kernel/crypt/hwrng.h>
#include<kernel/mm/memory.h>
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
static uintn_t wifi,supplicant,adapter;
static struct wireless_peer*efi_wifi_peer;

static bool check(bool success,const char*description){
	if(success)passed++;
	else{
		failed++;
		log_error("FAIL: %s",description);
	}
	return success;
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

static bool wait_token(volatile efi_status*status,uintn_t event,unsigned timeout_ms){
	uint64_t deadline=timer_read_milliseconds()+timeout_ms;
	while(*status==EFI_NOT_READY||!signaled(event)){
		if(timer_read_milliseconds()>=deadline)return false;
		task_yield();
	}
	return true;
}

static efi_status invoke(efi_wifi_method method,uint64_t*args){
	return efi_provider_invoke(domain,EFI_PROVIDER_WIFI,method,args);
}

static efi_status supplicant_data(efi_supplicant_data_type type,uint64_t data,uint64_t size){
	uint64_t args[4]={supplicant,type,data,size};
	return invoke(EFI_WIFI_SUPPLICANT_SET,args);
}

static bool set_credential(const char*password){
	static const uint8_t suite[]={0x00,0x0f,0xac,2};
	uintn_t ssid=scratch+OFF_DATA+0x100;
	memcpy((void*)mm_phys_to_virt(ssid),"aux-hwsim",9);
	memcpy((void*)mm_phys_to_virt(scratch+OFF_DATA+0x120),password,strlen(password));
	if(supplicant_data(efi_supplicant_80211_target_ssid_name,ssid,9))return false;
	memcpy((void*)mm_phys_to_virt(scratch+OFF_DATA+0x140),suite,sizeof(suite));
	if(supplicant_data(efi_supplicant_80211_akm_suite,scratch+OFF_DATA+0x140,sizeof(suite)))return false;
	return supplicant_data(
		efi_supplicant_80211_psk_password,scratch+OFF_DATA+0x120,strlen(password)
	)==EFI_SUCCESS;
}

static bool get_networks(void){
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
	if(!wait_token(&token->status,token_event,15000)||token->status!=EFI_SUCCESS||!token->result){
		log_error("scan token status 0x%llx result %llx",(unsigned long long)token->status,(unsigned long long)token->result);
		return false;
	}
	efi_80211_get_networks_result*result=(void*)mm_phys_to_virt((uintn_t)token->result);
	bool found=result->num_of_network_desc>=1&&result->network_desc[0].network.ssid.ssid_len==9&&
		!memcmp(result->network_desc[0].network.ssid.ssid,"aux-hwsim",9)&&signaled(token_event);
	efi_status freed=efi_domain_free_pool(domain,(uintn_t)token->result);
	token->result=NULL;
	return found&&freed==EFI_SUCCESS;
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
	if(start||!wait_token(&token->status,token_event,10000)||token->status!=EFI_SUCCESS){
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
	if(efi_protocol_lookup(domain,wifi,&gEfiSupplicantServiceBindingProtocolGuid,&binding)||!binding)return false;
	uint64_t args[2]={binding,scratch+OFF_DATA+0x400};
	if(invoke(EFI_WIFI_SUPPLICANT_CREATE_CHILD,args))return false;
	child=*(uintn_t*)at(OFF_DATA+0x400);
	uintn_t interface=0;
	efi_status status=efi_protocol_lookup(domain,child,&gEfiSupplicantProtocolGuid,&interface);
	args[0]=binding;
	args[1]=child;
	if(invoke(EFI_WIFI_SUPPLICANT_DESTROY_CHILD,args))return false;
	return status==EFI_SUCCESS&&interface&&child!=wifi;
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
	if(!wait_token(&token->status,token_event,(timeout+2)*1000)){
		log_error("connect token status 0x%llx result %u",(unsigned long long)token->status,token->result_code);
		return false;
	}
	if(code)*code=token->result_code;
	if(expect_success)return token->status==EFI_SUCCESS&&token->result_code==connect_success;
	return token->status==EFI_SUCCESS&&token->result_code==connect_failed_reason_unspecified;
}

static bool create_peer(bool secure,bool sae){
	struct wireless_peer*peer=secure?wireless_peer_create_secure():wireless_peer_create();
	if(!peer)return false;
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
static uint8_t station[6]={2,0,0,0,0,2};

static int wifi_selftest(void){
	passed=failed=0;
	domain=NULL;
	hw=NULL;
	efi_wifi_peer=NULL;
	if(!check(create_peer(false,false),"create a plain hwsim access point fixture"))goto out;
	if(!check((hw=mac80211_hwsim_create(station))!=NULL,"create an hwsim wireless station"))goto out;
	if(!check((domain=efi_domain_create(10,EFI_EXECUTION_EL0))!=NULL,"create an EFI Runtime for wireless protocols"))goto out;
	if(!check(!efi_execution_tables_create(domain),"publish the EFI wireless protocols"))goto out;
	check(
		!efi_protocol_first(domain,&gEfiWiFi2ProtocolGuid,&wifi)&&wifi,
		"the hwsim station exposes EFI WiFi2 on a controller handle"
	);
	check(
		!efi_protocol_first(domain,&gEfiSupplicantProtocolGuid,&supplicant)&&supplicant,
		"the same controller exposes the credential-only EFI Supplicant"
	);
	check(
		!efi_protocol_first(domain,&gEfiAdapterInformationProtocolGuid,&adapter)&&adapter,
		"the station exposes AdapterInformation for wireless link state"
	);
	if(!wifi||!supplicant||!adapter)goto out;
	uintn_t handles[1];
	check(
		efi_protocol_handles(domain,&gEfiWiFi2ProtocolGuid,handles,1)==1&&handles[0]==wifi&&
		efi_protocol_handles(domain,&gEfiSupplicantProtocolGuid,handles,1)==1&&handles[0]==wifi&&
		efi_protocol_handles(domain,&gEfiAdapterInformationProtocolGuid,handles,1)==1&&handles[0]==wifi,
		"WiFi2 Supplicant and AdapterInformation share one controller handle"
	);
	if(!check(
		!efi_domain_allocate_owned(domain,efi_bs_data,SCRATCH_PAGES,VM_READ|VM_WRITE,&scratch),
		"allocate token and network scratch memory"
	))goto out;
	memzero(at(OFF_TOKEN),SCRATCH_PAGES*PAGE_SIZE);
	if(!check(supplicant_lists(),"Supplicant exports the supported WPA2 and WPA3 AKM suites"))goto out;
	if(!check(supplicant_binding(),"Supplicant service binding creates and destroys a child"))goto out;
	if(!check(media_type(),"AdapterInformation reports wireless media type"))goto out;
	if(!check(media_state(EFI_NO_MEDIA),"AdapterInformation starts with no media"))goto out;
	if(!check(get_networks(),"scan finds the hwsim network and signals its token event"))goto out;
	if(!check(connect_network(0,10,true,NULL),"open network connect completes"))goto out;
	if(!check(link_is(ieee80211_authenticated_associated),"link state reports an authorized association"))goto out;
	if(!check(disconnect_network(),"open network disconnect completes"))goto out;

	wireless_peer_destroy(efi_wifi_peer);
	efi_wifi_peer=NULL;
	if(!check(create_peer(true,false),"recreate the access point as WPA2-PSK"))goto out;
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
	if(!check(connect_network(2,10,true,NULL),"WPA2 reconnects with the right passphrase"))goto out;
	if(!check(disconnect_network(),"WPA2 second disconnect completes"))goto out;

	wireless_peer_destroy(efi_wifi_peer);
	efi_wifi_peer=NULL;
	if(!check(create_peer(true,true),"recreate the access point as WPA3-SAE"))goto out;
	if(!check(set_credential("password"),"Supplicant stores the SAE passphrase"))goto out;
	if(!check(connect_network(8,20,true,NULL),"WPA3-SAE connect completes"))goto out;
	if(!check(disconnect_network(),"WPA3-SAE disconnect completes"))goto out;
out:
	if(domain){
		check(!efi_domain_destroy(domain),"destroy the WiFi Runtime with every station released");
		efi_domain_unref(domain);
	}
	if(hw)mac80211_hwsim_destroy(hw);
	if(efi_wifi_peer)wireless_peer_destroy(efi_wifi_peer);
	log_info("EFI WiFi self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_wifi,"efi-wifi","standard WiFi2, Supplicant and wireless AdapterInformation",wifi_selftest,0);
