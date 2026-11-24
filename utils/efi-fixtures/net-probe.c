/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<efi/efi_spec.h>
#include<efi/protocols/service_binding.h>
#include<efi/protocols/adapter_information.h>
#include<efi/protocols/simple_network.h>
#include<efi/protocols/ip4_config2.h>
#include<efi/protocols/ip6_config.h>
#include<efi/protocols/ip4.h>
#include<efi/protocols/udp4.h>
#include <efi/protocols/dns4.h>
#include <efi/protocols/dhcp4.h>
#include<efi/protocols/tcp4.h>
#include<efi/protocols/arp.h>
#include<efi/protocols/vlan_config.h>
#include<efi/protocols/device_path.h>
#include<efi/protocols/loaded_image.h>

#define NET_FRAME_MAX 2048U
#define NET_POLL_MS 10000U
#define NET_WATCHDOG_MS 120000U

static uint16_t NET_UDP_PORT;
static uint16_t NET_TCP_PORT;
static bool restricted;

typedef struct net_interface{
	efi_handle handle;
	efi_simple_network_protocol*snp;
	efi_adapter_information_protocol*adapter;
	efi_ip4_config2_protocol*config;
	efi_service_binding_protocol*ip4_binding;
	efi_service_binding_protocol*udp4_binding;
	efi_service_binding_protocol*tcp4_binding;
	efi_service_binding_protocol*arp_binding;
	efi_service_binding_protocol *mnp_binding;
	efi_service_binding_protocol *dhcp4_binding;
	efi_service_binding_protocol *dns4_binding;
	efi_vlan_config_protocol*vlan;
}net_interface;

static efi_boot_services*bs;
static efi_system_table*system_table;

void*memcpy(void*destination,const void*source,size_t size){
	volatile uint8_t*out=destination;
	const uint8_t*in=source;
	for(size_t i=0;i<size;i++)out[i]=in[i];
	return destination;
}

void*memset(void*destination,int value,size_t size){
	volatile uint8_t*out=destination;
	for(size_t i=0;i<size;i++)out[i]=(uint8_t)value;
	return destination;
}

int memcmp(const void*left,const void*right,size_t size){
	const uint8_t*a=left,*b=right;
	for(size_t i=0;i<size;i++)if(a[i]!=b[i])return a[i]<b[i]?-1:1;
	return 0;
}

static bool say(const char*message){
	if(!bs)return false;
	efi_system_table*st=system_table;
	char16 text[160];
	size_t i=0;
	while(message[i]&&i<ARRAY_SIZE(text)-3){
		text[i]=(char16)(uint8_t)message[i];
		i++;
	}
	text[i++]='\r';
	text[i++]='\n';
	text[i]=0;
	return st->con_stdout&&st->con_stdout->output_string(st->con_stdout,text)==EFI_SUCCESS;
}

static bool require(bool condition,const char*message){
	if(condition)return true;
	say("FAIL: network probe: ");
	say(message);
	return false;
}

static bool wait_event(efi_event event,const char*message){
	efi_event watchdog=NULL;
	if(!require(bs->create_event(EVT_TIMER,TPL_APPLICATION,NULL,NULL,&watchdog)==EFI_SUCCESS,
		"create a completion watchdog"))return false;
	efi_status status=bs->set_timer(watchdog,timer_relative,NET_WATCHDOG_MS*10000ULL);
	if(status!=EFI_SUCCESS){
		bs->close_event(watchdog);
		return require(false,"arm the completion watchdog");
	}
	efi_event events[2]={event,watchdog};
	uintn_t index=0;
	status=bs->wait_for_event(ARRAY_SIZE(events),events,&index);
	bs->set_timer(watchdog,timer_cancel,0);
	bs->close_event(watchdog);
	if(status!=EFI_SUCCESS)return require(false,message);
	if(index!=0)return require(false,"completion watchdog expired");
	return true;
}

static bool create_event(efi_event*event,const char*message){
	return require(bs->create_event(0,TPL_APPLICATION,NULL,NULL,event)==EFI_SUCCESS,message);
}

static efi_status close_event(efi_event event){
	efi_status status=bs->close_event(event);
	require(status==EFI_SUCCESS,"close completion event");
	return status;
}

static bool locate_interface(net_interface*nic){
	efi_guid snp_guid=EFI_SIMPLE_NETWORK_PROTOCOL_GUID;
	efi_handle*handles=NULL;
	uintn_t count=0;
	if(!require(bs->locate_handle_buffer(search_by_protocol,&snp_guid,NULL,&count,&handles)==EFI_SUCCESS,
		"locate a Simple Network Protocol handle"))return false;
	if(!require(count>=1&&handles,"Simple Network Protocol handle count is nonzero")){
		bs->free_pool(handles);
		return false;
	}
	nic->handle=handles[0];
	bs->free_pool(handles);
	efi_guid adapter_guid=EFI_ADAPTER_INFORMATION_PROTOCOL_GUID;
	efi_guid config_guid=EFI_IP4_CONFIG2_PROTOCOL_GUID;
	efi_guid ip4_guid=EFI_IP4_SERVICE_BINDING_PROTOCOL_GUID;
	efi_guid udp4_guid=EFI_UDP4_SERVICE_BINDING_PROTOCOL_GUID;
	efi_guid tcp4_guid=EFI_TCP4_SERVICE_BINDING_PROTOCOL_GUID;
	efi_guid arp_guid=EFI_ARP_SERVICE_BINDING_PROTOCOL_GUID;
	efi_guid mnp_guid = EFI_MANAGED_NETWORK_SERVICE_BINDING_PROTOCOL_GUID;
	efi_guid dhcp_guid = EFI_DHCP4_SERVICE_BINDING_PROTOCOL_GUID;
	efi_guid dns_guid = EFI_DNS4_SERVICE_BINDING_PROTOCOL_GUID;
	efi_guid vlan_guid=EFI_VLAN_CONFIG_PROTOCOL_GUID;
	return require(bs->handle_proto(nic->handle, &snp_guid,
					(void **)&nic->snp) == EFI_SUCCESS,
		       "open Simple Network Protocol on its handle") &&
	       require(bs->handle_proto(nic->handle, &adapter_guid,
					(void **)&nic->adapter) == EFI_SUCCESS,
		       "open Adapter Information Protocol") &&
	       require(bs->handle_proto(nic->handle, &config_guid,
					(void **)&nic->config) == EFI_SUCCESS,
		       "open Ip4Config2 Protocol") &&
	       require(bs->handle_proto(nic->handle, &ip4_guid,
					(void **)&nic->ip4_binding) ==
			       EFI_SUCCESS,
		       "open Ip4 service binding") &&
	       require(bs->handle_proto(nic->handle, &udp4_guid,
					(void **)&nic->udp4_binding) ==
			       EFI_SUCCESS,
		       "open Udp4 service binding") &&
	       require(bs->handle_proto(nic->handle, &tcp4_guid,
					(void **)&nic->tcp4_binding) ==
			       EFI_SUCCESS,
		       "open Tcp4 service binding") &&
	       require(bs->handle_proto(nic->handle, &arp_guid,
					(void **)&nic->arp_binding) ==
			       EFI_SUCCESS,
		       "open Arp service binding") &&
	       require(bs->handle_proto(nic->handle, &mnp_guid,
					(void **)&nic->mnp_binding) ==
			       EFI_SUCCESS,
		       "open Managed Network service binding") &&
	       require(bs->handle_proto(nic->handle, &dhcp_guid,
					(void **)&nic->dhcp4_binding) ==
			       EFI_SUCCESS,
		       "open Dhcp4 service binding") &&
	       require(bs->handle_proto(nic->handle, &dns_guid,
					(void **)&nic->dns4_binding) ==
			       EFI_SUCCESS,
		       "open Dns4 service binding") &&
	       require(bs->handle_proto(nic->handle, &vlan_guid,
					(void **)&nic->vlan) == EFI_SUCCESS,
		       "open VlanConfig Protocol");
}

static bool check_device_path(net_interface*nic){
	efi_guid guid=EFI_DEVICE_PATH_PROTOCOL_GUID;
	efi_device_path_protocol*path=NULL;
	if(!require(bs->handle_proto(nic->handle,&guid,(void**)&path)==EFI_SUCCESS,
		"open the NIC device path"))return false;
	if(!require(path->type==MESSAGING_DEVICE_PATH&&path->sub_type==MSG_MAC_ADDR_DP&&
		path->length==sizeof(mac_addr_device_path),"NIC path starts with a MAC address node"))return false;
	mac_addr_device_path*mac=(void*)path;
	if(!require(!memcmp(mac->mac.Addr,nic->snp->mode->perm_addr.Addr,6)&&mac->type==1,
		"MAC device path reports the Ethernet station address"))return false;
	efi_device_path_protocol*end=(void*)((uint8_t*)path+path->length);
	return require(end->type==DEVICE_PATH_TYPE_END&&end->sub_type==DEVICE_PATH_SUB_TYPE_END,
		"MAC device path ends exactly at an end node");
}

static bool check_adapter(net_interface*nic){
	efi_guid*types=NULL;
	uintn_t count=0;
	if(!require(nic->adapter->get_supported_types(nic->adapter,&types,&count)==EFI_SUCCESS&&
		types&&count==2,"AdapterInformation allocates two supported types"))return false;
	bool state=false,media=false;
	for(uintn_t i=0;i<count;i++){
		state|=!memcmp(&types[i],&(efi_guid)EFI_ADAPTER_INFO_MEDIA_STATE_GUID,sizeof(efi_guid));
		media|=!memcmp(&types[i],&(efi_guid)EFI_ADAPTER_INFO_MEDIA_TYPE_GUID,sizeof(efi_guid));
	}
	if(!require(state&&media,"supported types contain media state and media type")){
		bs->free_pool(types);
		return false;
	}
	if(!require(bs->free_pool(types)==EFI_SUCCESS,"free the supported type list"))return false;
	efi_guid state_guid=EFI_ADAPTER_INFO_MEDIA_STATE_GUID;
	efi_adapter_info_media_state*state_info=NULL;
	uintn_t size=0;
	if(!require(nic->adapter->get_information(nic->adapter,&state_guid,
		(void**)&state_info,&size)==EFI_SUCCESS&&state_info&&
		size==sizeof(*state_info)&&state_info->media_state==EFI_SUCCESS,
		"media state is connected")){
		if(state_info)bs->free_pool(state_info);
		return false;
	}
	if(!require(bs->free_pool(state_info)==EFI_SUCCESS,"free media state information"))return false;
	efi_guid type_guid=EFI_ADAPTER_INFO_MEDIA_TYPE_GUID;
	efi_adapter_info_media_type*type_info=NULL;
	size=0;
	if(!require(nic->adapter->get_information(nic->adapter,&type_guid,
		(void**)&type_info,&size)==EFI_SUCCESS&&type_info&&
		size==sizeof(*type_info)&&type_info->media_type==1,
		"media type is Ethernet")){
		if(type_info)bs->free_pool(type_info);
		return false;
	}
	if(!require(bs->free_pool(type_info)==EFI_SUCCESS,"free media type information"))return false;
	efi_guid unknown={0};
	void*block=NULL;
	size=0;
	return require(nic->adapter->get_information(nic->adapter,&unknown,&block,&size)==EFI_UNSUPPORTED,
		"unknown adapter information is rejected");
}

static bool snp_live_arp(net_interface*nic){
	uint8_t request[42]={
		0xff,0xff,0xff,0xff,0xff,0xff,
		0,0,0,0,0,0,
		0x08,0x06,
		0x00,0x01,0x08,0x00,0x06,0x04,0x00,0x01,
		0,0,0,0,0,0,
		10,0,2,15,
		0,0,0,0,0,0,
		10,0,2,2,
	};
	memcpy(request+6,nic->snp->mode->cur_addr.Addr,6);
	memcpy(request+22,nic->snp->mode->cur_addr.Addr,6);
	efi_mac_address source=nic->snp->mode->cur_addr;
	efi_mac_address destination={{0xff,0xff,0xff,0xff,0xff,0xff}};
	uint16_t arp_protocol=0x0806;
	uint8_t frame[NET_FRAME_MAX];
	for(unsigned transmission=0;transmission<3;transmission++){
		if(!require(nic->snp->transmit(nic->snp,14,sizeof(request),request,
			&source,&destination,&arp_protocol)==EFI_SUCCESS,
			"SNP transmits a live ARP request"))return false;
		bool recycled=false;
		for(unsigned attempt=0;attempt<100&&!recycled;attempt++){
			uint32_t interrupt=0;
			void*buffer=NULL;
			if(!require(nic->snp->getstatus(nic->snp,&interrupt,&buffer)==EFI_SUCCESS,
				"SNP GetStatus reads the transmit state"))return false;
			if(interrupt==EFI_SIMPLE_NETWORK_TRANSMIT_INTERRUPT&&buffer==request)
				recycled=true;
			else bs->stall(10000);
		}
		if(!require(recycled,"SNP GetStatus reports the transmit buffer as recycled"))
			return false;
		for(unsigned attempt=0;attempt<NET_POLL_MS/10;attempt++){
			uintn_t header=0,size=1;
			efi_mac_address receive_source,receive_destination;
			uint16_t protocol=0;
			efi_status status=nic->snp->receive(nic->snp,&header,&size,frame,
				&receive_source,&receive_destination,&protocol);
			if(status==EFI_BUFFER_TOO_SMALL){
				if(!require(size>1,"SNP Receive reports the required frame size"))return false;
				size=sizeof(frame);
				status=nic->snp->receive(nic->snp,&header,&size,frame,
					&receive_source,&receive_destination,&protocol);
			}
			if(status==EFI_SUCCESS&&header>=14&&size>=42&&
				protocol==arp_protocol&&
				!memcmp(frame+12,"\x08\x06",2)&&frame[20]==0&&frame[21]==2&&
				!memcmp(frame+28,"\x0a\x00\x02\x02",4)&&
				!memcmp(frame+38,"\x0a\x00\x02\x0f",4))
				return true;
			bs->stall(10000);
		}
	}
	return require(false,"SNP receives the live ARP reply for 10.0.2.2");
}

static bool snp_start(net_interface*nic){
	efi_simple_network_protocol*snp=nic->snp;
	if(!require(snp->revision==EFI_SIMPLE_NETWORK_PROTOCOL_REVISION&&snp->mode&&
		snp->mode->state==efi_simple_network_stopped,"SNP starts stopped with the standard revision"))return false;
	if(!require(snp->start(snp)==EFI_SUCCESS&&snp->mode->state==efi_simple_network_started,
		"SNP Start transitions to started"))return false;
	if(!require(snp->start(snp)==EFI_ALREADY_STARTED,"SNP Start is idempotent only by error status"))return false;
	if(!require(snp->initialize(snp,0,0)==EFI_SUCCESS&&snp->mode->state==efi_simple_network_initialized,
		"SNP Initialize transitions to initialized"))return false;
	if(!require(snp->initialize(snp,0,0)==EFI_ALREADY_STARTED,"SNP Initialize rejects a second initialization"))
		return false;
	uint32_t mask=snp->mode->receive_filter_mask;
	uint32_t filters=EFI_SIMPLE_NETWORK_RECEIVE_UNICAST|EFI_SIMPLE_NETWORK_RECEIVE_BROADCAST;
	if(!require((mask&filters)==filters&&snp->receive_filters(snp,filters,0,0,0,NULL)==EFI_SUCCESS,
		"SNP installs the unicast and broadcast receive filters"))return false;
	uint8_t multicast[6]={1,0,0x5e,0,0,1};
	efi_mac_address multicast_mac={{6}};
	memcpy(multicast_mac.Addr,multicast,6);
	if(!require(snp->receive_filters(snp,0,0,1,1,&multicast_mac)==EFI_SUCCESS&&
		snp->mode->mcast_filter_count==1&&!memcmp(snp->mode->mcast_filter[0].Addr,multicast,6),
		"SNP records a multicast receive filter"))return false;
	uint8_t bad_address[6]={1,2,3,4,5,6};
	efi_mac_address bad={{6}};
	memcpy(bad.Addr,bad_address,6);
	if(!require(snp->station_address(snp,0,&bad)==EFI_INVALID_PARAMETER,
		"SNP rejects a multicast station address"))return false;
	uintn_t size=0;
	if(!require(snp->statistics(snp,0,&size,NULL)==EFI_BUFFER_TOO_SMALL&&
		size==sizeof(efi_network_statistics),"SNP statistics reports its required size"))return false;
	efi_network_statistics stats;
	if(!require(snp->statistics(snp,0,&size,&stats)==EFI_SUCCESS,"SNP returns network statistics"))
		return false;
	uint32_t interrupt=UINT32_MAX;
	void*tx_buffer=NULL;
	if(!require(snp->getstatus(snp,&interrupt,&tx_buffer)==EFI_SUCCESS&&interrupt==0&&!tx_buffer,
		"SNP reports idle transmit status"))return false;
	efi_ip_address address={.v4={.Addr={224,0,0,1}}};
	efi_mac_address mapped;
	if(!require(snp->mcast_ip_to_mac(snp,0,&address,&mapped)==EFI_SUCCESS&&
		!memcmp(mapped.Addr,multicast,6),"SNP maps IPv4 multicast to Ethernet"))return false;
	if(!require(snp->nvdata(snp,0,0,0,NULL)==EFI_SUCCESS&&
		snp->nvdata(snp,0,0,1,NULL)==EFI_UNSUPPORTED,"SNP reports absent nonvolatile storage"))return false;
	if(!snp_live_arp(nic))return false;
	if(!require(snp->shutdown(snp)==EFI_SUCCESS&&snp->mode->state==efi_simple_network_started,
		"SNP Shutdown leaves the adapter started"))return false;
	if(!require(snp->start(snp)==EFI_ALREADY_STARTED,
		"SNP remains started after Shutdown"))return false;
	return require(snp->initialize(snp,0,0)==EFI_SUCCESS,
		"SNP reinitializes after a clean shutdown");
}

static bool get_data(net_interface*nic,efi_ip4_config2_data_type type,void**data,uintn_t*size,const char*label){
	for(unsigned attempt=0;attempt<4;attempt++){
		efi_status status=nic->config->get_data(nic->config,type,size,NULL);
		if(!require(status==EFI_BUFFER_TOO_SMALL&&*size,"Ip4Config2 reports a nonzero data size")){say(label);return false;}
		if(!require(bs->alloc_pool(efi_bs_data,*size,data)==EFI_SUCCESS&&*data,
			"Ip4Config2 allocates its query result"))return false;
		status=nic->config->get_data(nic->config,type,size,*data);
		if(status==EFI_SUCCESS)return true;
		bs->free_pool(*data);
		*data=NULL;
		if(status!=EFI_BUFFER_TOO_SMALL){say(status==EFI_DEVICE_ERROR?"device error":status==EFI_INVALID_PARAMETER?"invalid parameter":"other status");break;}
	}
	require(false,"Ip4Config2 GetData returns the complete value");
	say(label);
	return false;
}

static bool ip6_value_unchanged(efi_ip6_config_protocol*config,efi_ip6_config_data_type type,
	void*scratch,uintn_t capacity,const void*saved,uintn_t size,efi_status status){
	memset(scratch,0xa5,capacity);
	uintn_t actual=capacity;
	return config->get_data(config,type,&actual,scratch)==status&&actual==size&&
		(status==EFI_NOT_FOUND||!memcmp(scratch,saved,size));
}

static bool test_ip6_read_only(efi_ip6_config_protocol*config){
	static const char*const names[]={
		"interface","alternative interface ID","policy","DAD count",
		"manual address","gateway","DNS server",
	};
	uint8_t proposed[32]={0x20,1,0x0d,0xb8};
	const uintn_t capacity=16384;
	void*scratch=NULL,*saved=NULL;
	efi_event first=NULL,second=NULL,unused=NULL;
	bool ok=false;

	static_assert(ARRAY_SIZE(names)==efi_ip6_config_maximum,"Ip6Config selector coverage");
	if(!require(bs->alloc_pool(efi_bs_data,capacity,&scratch)==EFI_SUCCESS&&
		bs->alloc_pool(efi_bs_data,capacity,&saved)==EFI_SUCCESS,
		"allocate Ip6Config snapshot storage")||
		!create_event(&first,"create an Ip6Config notification event")||
		!create_event(&second,"create a second Ip6Config notification event")||
		!create_event(&unused,"create an unregistered Ip6Config event"))goto done;
	ok=true;
	for(unsigned i=0;i<ARRAY_SIZE(names);i++){
		efi_ip6_config_data_type type=(efi_ip6_config_data_type)i;
		memset(scratch,0xa5,capacity);
		uintn_t size=capacity;
		efi_status status=config->get_data(config,type,&size,scratch);
		if(!require((status==EFI_SUCCESS&&size<=capacity)||
			(status==EFI_NOT_FOUND&&size==capacity),"read a valid Ip6Config snapshot")){
			ok=false;
			continue;
		}
		/* Reuse scratch so inline pointers compare at the same address. */
		if(status==EFI_SUCCESS)memcpy(saved,scratch,size);
		if(!require(config->set_data(config,type,sizeof(proposed),proposed)==EFI_WRITE_PROTECTED&&
			config->set_data(config,type,0,NULL)==EFI_WRITE_PROTECTED&&
			config->set_data(config,type,1,NULL)==EFI_WRITE_PROTECTED&&
			config->set_data(config,type,UINTN_MAX,(void*)UINTN_MAX)==EFI_WRITE_PROTECTED,
			"Ip6Config denies SetData before checking the buffer")){
			say(names[i]);
			ok=false;
		}
		ok&=require(ip6_value_unchanged(config,type,scratch,capacity,saved,size,status),
			"Ip6Config value is unchanged after SetData");
		ok&=require(config->register_data_notify(config,type,first)==EFI_SUCCESS&&
			config->register_data_notify(config,type,first)==EFI_ACCESS_DENIED&&
			config->register_data_notify(config,type,second)==EFI_SUCCESS&&
			bs->check_event(first)==EFI_NOT_READY&&bs->check_event(second)==EFI_NOT_READY&&
			ip6_value_unchanged(config,type,scratch,capacity,saved,size,status),
			"Ip6Config registers multiple events and rejects duplicates");
		ok&=require(config->unregister_data_notify(config,type,first)==EFI_SUCCESS&&
			config->unregister_data_notify(config,type,first)==EFI_NOT_FOUND&&
			config->unregister_data_notify(config,type,second)==EFI_SUCCESS&&
			config->unregister_data_notify(config,type,unused)==EFI_NOT_FOUND&&
			bs->check_event(first)==EFI_NOT_READY&&bs->check_event(second)==EFI_NOT_READY&&
			ip6_value_unchanged(config,type,scratch,capacity,saved,size,status),
			"Ip6Config unregister removes exactly the registered event");
	}
	ok&=require(config->register_data_notify(config,efi_ip6_config_maximum,first)==EFI_UNSUPPORTED&&
		config->unregister_data_notify(config,efi_ip6_config_maximum,first)==EFI_NOT_FOUND&&
		config->register_data_notify(config,efi_ip6_config_policy,NULL)==EFI_INVALID_PARAMETER&&
		config->unregister_data_notify(config,efi_ip6_config_policy,NULL)==EFI_INVALID_PARAMETER&&
		config->register_data_notify(NULL,efi_ip6_config_policy,first)==EFI_INVALID_PARAMETER&&
		config->unregister_data_notify(NULL,efi_ip6_config_policy,first)==EFI_INVALID_PARAMETER,
		"Ip6Config notification errors distinguish selector, event and protocol");
	ok&=require(config->set_data(config,efi_ip6_config_maximum,1,NULL)==EFI_UNSUPPORTED&&
		config->set_data(config,(efi_ip6_config_data_type)-1,sizeof(proposed),proposed)==EFI_UNSUPPORTED,
		"Ip6Config distinguishes undefined SetData selectors");
done:
	if(unused)ok=(close_event(unused)==EFI_SUCCESS)&&ok;
	if(second)ok=(close_event(second)==EFI_SUCCESS)&&ok;
	if(first)ok=(close_event(first)==EFI_SUCCESS)&&ok;
	if(saved)bs->free_pool(saved);
	if(scratch)bs->free_pool(scratch);
	return ok;
}

static bool test_ip6_output(efi_ip6_config_protocol*config){
	const efi_ip6_config_data_type type=efi_ip6_config_policy;
	struct{
		uintn_t size;
		efi_ip6_config_policy_value policy;
		uint32_t canary;
	}output={.size=0,.policy=(efi_ip6_config_policy_value)0x55,.canary=0xa55aa55a};
	bool ok=true;

	ok&=require(config->get_data(config,type,&output.size,(void*)UINTN_MAX)==EFI_BUFFER_TOO_SMALL&&
		output.size==sizeof(output.policy),"zero capacity does not use the data address");
	output.size=0;
	ok&=require(config->get_data(config,type,&output.size,NULL)==EFI_BUFFER_TOO_SMALL&&
		output.size==sizeof(output.policy),"zero capacity accepts a NULL data pointer");
	output.size=sizeof(output.policy);
	ok&=require(config->get_data(config,type,&output.size,NULL)==EFI_INVALID_PARAMETER&&
		output.size==sizeof(output.policy),"nonzero capacity requires a data pointer");
	output.size=1;
	ok&=require(config->get_data(config,type,&output.size,&output.policy)==EFI_BUFFER_TOO_SMALL&&
		output.size==sizeof(output.policy)&&output.policy==(efi_ip6_config_policy_value)0x55,
		"one byte returns the required size without touching the data buffer");
	output.size=1;
	ok&=require(config->get_data(config,type,&output.size,&output.size)==EFI_INVALID_PARAMETER&&
		output.size==1,"short overlapping outputs are rejected without writing the size");
	output.size=sizeof(output.policy)+1;
	ok&=require(config->get_data(config,type,&output.size,(void*)((uintn_t)&output.size-1))==EFI_INVALID_PARAMETER&&
		output.size==sizeof(output.policy)+1,"partial overlap below size is rejected");
	output.size=UINTN_MAX;
	ok&=require(config->get_data(config,type,&output.size,&output.policy)==EFI_INVALID_PARAMETER&&
		output.size==UINTN_MAX&&output.policy==(efi_ip6_config_policy_value)0x55,
		"UINTN_MAX capacity cannot wrap the output range");
	output.size=sizeof(output.policy);
	ok&=require(config->get_data(config,type,&output.size,&output.policy)==EFI_SUCCESS&&
		output.size==sizeof(output.policy)&&output.canary==0xa55aa55a,
		"adjacent size and data buffers succeed without touching the canary");
	return ok;
}

static bool test_ip6_config(net_interface*nic){
	efi_guid guid=EFI_IP6_CONFIG_PROTOCOL_GUID;
	efi_ip6_config_protocol*config=NULL;
	if(!require(bs->handle_proto(nic->handle,&guid,(void**)&config)==EFI_SUCCESS&&config,
		"Ip6Config is installed on the SNP handle"))return false;
	bool review_ok=test_ip6_read_only(config);
	review_ok=test_ip6_output(config)&&review_ok;
	uintn_t size=0;
	if(!require(config->get_data(config,efi_ip6_config_interface,&size,NULL)==EFI_BUFFER_TOO_SMALL&&
		size>=sizeof(efi_ip6_config_interface_info),"Ip6Config probes the interface size"))return false;
	void*buffer=NULL;
	uintn_t capacity=16384;
	if(!require(size<=capacity&&bs->alloc_pool(efi_bs_data,capacity,&buffer)==EFI_SUCCESS,
		"allocate the Ip6Config interface buffer"))return false;
	efi_ip6_config_interface_info*info=buffer;
	uintn_t short_size=sizeof(*info)-1;
	memset(info,0xa5,capacity);
	size=capacity;
	bool ok=require(config->get_data(config,efi_ip6_config_interface,&short_size,info)==EFI_BUFFER_TOO_SMALL&&
		short_size>=sizeof(*info)&&info->if_type==0xa5,"short Ip6Config buffer is left untouched")&&
		require(config->get_data(config,efi_ip6_config_interface,&size,info)==EFI_SUCCESS&&
			size<=capacity&&size==sizeof(*info)+info->address_info_count*sizeof(efi_ip6_address_info)+
			info->route_count*sizeof(efi_ip6_route_table)&&info->name[0]&&info->if_type==nic->snp->mode->if_type&&
			info->hw_address_size==6&&!memcmp(info->hw_address.Addr,nic->snp->mode->cur_addr.Addr,6)&&
			info->address_info==(info->address_info_count?(efi_ip6_address_info*)(info+1):NULL)&&
			info->route_table==(info->route_count?
				(efi_ip6_route_table*)((uint8_t*)(info+1)+info->address_info_count*sizeof(efi_ip6_address_info)):NULL),
			"Ip6Config returns NIC identity and guest-relative list pointers");
	bs->free_pool(buffer);
	if(!ok)return false;
	efi_ip6_config_policy_value policy;
	size=sizeof(policy);
	if(!require(config->get_data(config,efi_ip6_config_policy,&size,&policy)==EFI_SUCCESS&&
		size==sizeof(policy)&&(policy==efi_ip6_config_manual||policy==efi_ip6_config_automatic),
		"Ip6Config returns the native policy"))return false;
	uint32_t transmits=0;
	size=sizeof(transmits);
	if(!require(config->get_data(config,efi_ip6_config_dup_addr_detect_transmits,&size,&transmits)==EFI_SUCCESS&&
		size==sizeof(transmits)&&transmits==1,"Ip6Config returns the native DAD probe count"))return false;
	size=0;
	if(!require(config->get_data(config,efi_ip6_config_alt_interface_id,&size,NULL)==EFI_NOT_FOUND&&size==0,
		"Ip6Config reports no alternative interface ID"))return false;
	size=capacity;
	if(!require(config->get_data(NULL,efi_ip6_config_interface,&size,NULL)==EFI_INVALID_PARAMETER&&
		config->get_data(config,efi_ip6_config_interface,NULL,NULL)==EFI_INVALID_PARAMETER&&
		config->get_data(config,efi_ip6_config_interface,&size,NULL)==EFI_INVALID_PARAMETER&&
		config->get_data(config,efi_ip6_config_interface,&size,(void*)(UINTN_MAX-7))==EFI_INVALID_PARAMETER&&
		size==capacity,"Ip6Config rejects invalid guest ranges and This"))return false;
	size=sizeof(policy);
	if(!require(config->get_data(config,efi_ip6_config_maximum,&size,&policy)==EFI_NOT_FOUND,
		"Ip6Config rejects an undefined selector"))return false;
	if(!require(config->register_data_notify(config,efi_ip6_config_interface,NULL)==EFI_INVALID_PARAMETER&&
		config->unregister_data_notify(config,efi_ip6_config_interface,NULL)==EFI_INVALID_PARAMETER,
		"Ip6Config rejects a missing notification event"))return false;
	if(!review_ok)return false;
	say("EFI IPv6 configuration probe passed");
	return true;
}

static bool configure_ipv4(net_interface*nic){
	uint32_t policy=efi_ip4_config2_policy_static;
	if(!require(nic->config->set_data(nic->config,efi_ip4_config2_data_type_policy,
		sizeof(policy),&policy)==EFI_SUCCESS,"Ip4Config2 selects static configuration"))return false;
	efi_event notify=NULL;
	if(!create_event(&notify,"create an Ip4Config2 notification event"))return false;
	if(!require(nic->config->register_data_notify(nic->config,
		efi_ip4_config2_data_type_manual_address,notify)==EFI_SUCCESS,
		"Ip4Config2 registers a manual-address notification"))return false;
	efi_ip4_config2_manual_address manual={
		.address={.Addr={10,0,2,15}},
		.subnet_mask={.Addr={255,255,255,0}},
	};
	efi_status status=nic->config->set_data(nic->config,efi_ip4_config2_data_type_manual_address,
		sizeof(manual),&manual);
	if(!require(status==EFI_SUCCESS,"Ip4Config2 installs a static address"))return false;
	if(!require(wait_event(notify,"manual-address notification arrives"),"notification wait failed")){
		close_event(notify);
		return false;
	}
	if(!require(nic->config->unregister_data_notify(nic->config,efi_ip4_config2_data_type_manual_address,notify)==EFI_SUCCESS,
		"Ip4Config2 unregisters the manual-address notification"))return false;
	if(!require(close_event(notify)==EFI_SUCCESS,"close the manual-address notification"))return false;
	efi_ipv4_address gateway={.Addr={10,0,2,2}};
	if(!require(nic->config->set_data(nic->config,efi_ip4_config2_data_type_gateway,
		sizeof(gateway),&gateway)==EFI_SUCCESS,"Ip4Config2 installs the default gateway"))return false;
	efi_ipv4_address duplicate[2]={{.Addr={10,0,2,2}},{.Addr={10,0,2,2}}};
	if(!require(nic->config->set_data(nic->config,efi_ip4_config2_data_type_gateway,
		sizeof(duplicate),duplicate)==EFI_INVALID_PARAMETER,
		"Ip4Config2 rejects duplicate gateway entries"))return false;
	efi_ipv4_address dns={.Addr={10,0,2,3}};
	if(!require(nic->config->set_data(nic->config,efi_ip4_config2_data_type_dns_server,
		sizeof(dns),&dns)==EFI_SUCCESS,"Ip4Config2 installs a DNS server"))return false;
	if(!require(nic->config->set_data(nic->config,efi_ip4_config2_data_type_dns_server,
		0,NULL)!=EFI_SUCCESS,"Ip4Config2 rejects an empty DNS list"))return false;
	void*data=NULL;
	uintn_t size=0;
	if(!get_data(nic,efi_ip4_config2_data_type_interface_info,&data,&size,"interface info")){
		return false;
	}
	efi_ip4_config2_interface_info*info=data;
	bool valid=!memcmp(info->station_address.Addr,manual.address.Addr,4)&&
		!memcmp(info->subnet_mask.Addr,manual.subnet_mask.Addr,4)&&info->hw_address_size==6&&
		info->route_table_size>=sizeof(efi_ip4_route_table)&&info->route_table&&
		!(info->route_table_size%sizeof(efi_ip4_route_table));
	if(!require(valid,"Ip4Config2 interface information reflects static addressing")){
		bs->free_pool(data);
		return false;
	}
	bs->free_pool(data);
	data=NULL;
	size=0;
	if(!get_data(nic,efi_ip4_config2_data_type_policy,&data,&size,"policy"))return false;
	valid=size==sizeof(uint32_t)&&*(uint32_t*)data==efi_ip4_config2_policy_static;
	if(!require(bs->free_pool(data)==EFI_SUCCESS&&valid,"Ip4Config2 policy reads back as static"))
		return false;
	data=NULL;
	size=0;
	if(!get_data(nic,efi_ip4_config2_data_type_manual_address,&data,&size,"manual address"))return false;
	valid=size==sizeof(manual)&&!memcmp(data,&manual,sizeof(manual));
	if(!require(bs->free_pool(data)==EFI_SUCCESS&&valid,"Ip4Config2 manual address reads back"))return false;
	data=NULL;
	size=0;
	if(!get_data(nic,efi_ip4_config2_data_type_gateway,&data,&size,"gateway"))return false;
	efi_ip4_route_table*routes=data;
	valid=size==sizeof(efi_ip4_route_table)&&
		!memcmp(routes[0].gateway_address.Addr,gateway.Addr,4);
	if(!require(bs->free_pool(data)==EFI_SUCCESS&&valid,
		"duplicate gateway rejection preserves the previous route"))return false;
	data=NULL;
	size=0;
	if(!get_data(nic,efi_ip4_config2_data_type_dns_server,&data,&size,"dns"))return false;
	valid=size==sizeof(dns)&&!memcmp(data,&dns,sizeof(dns));
	return require(bs->free_pool(data)==EFI_SUCCESS&&valid,"Ip4Config2 DNS server reads back");
}

static bool create_child(efi_service_binding_protocol*binding,const efi_guid*protocol,
	efi_handle*handle,void**interface,const char*message){
	if(!require(binding->create_child(binding,handle)==EFI_SUCCESS&&*handle,
		message))return false;
	if(!require(bs->handle_proto(*handle,protocol,interface)==EFI_SUCCESS,
		"open the new child protocol"))return false;
	return true;
}

static bool destroy_child(efi_service_binding_protocol*binding,efi_handle handle,const char*message){
	return require(binding->destroy_child(binding,handle)==EFI_SUCCESS,message);
}

static bool test_dhcp4(net_interface *nic)
{
	efi_handle handle = NULL;
	efi_dhcp4_protocol *dhcp = NULL;
	efi_guid guid = EFI_DHCP4_PROTOCOL_GUID;
	if (!create_child(nic->dhcp4_binding, &guid, &handle, (void **)&dhcp,
			  "create a Dhcp4 child"))
		return false;
	efi_dhcp4_config_data config = { 0 };
	if (!require(dhcp->configure(dhcp, &config) == EFI_SUCCESS,
		     "configure Dhcp4"))
		return false;
	uint8_t seed_storage[sizeof(efi_dhcp4_packet) + 250] = { 0 };
	efi_dhcp4_packet *seed = (void *)seed_storage;
	seed->size = sizeof(seed_storage);
	seed->length = 244;
	seed->packet[0] = 1;
	seed->packet[1] = 1;
	seed->packet[2] = 6;
	seed->packet[4] = 0x12;
	seed->packet[5] = 0x34;
	seed->packet[6] = 0x56;
	seed->packet[7] = 0x78;
	seed->packet[10] = 0x80;
	memcpy(seed->packet + 28, nic->snp->mode->cur_addr.Addr, 6);
	seed->packet[236] = 99;
	seed->packet[237] = 130;
	seed->packet[238] = 83;
	seed->packet[239] = 99;
	seed->packet[240] = 53;
	seed->packet[241] = 1;
	seed->packet[242] = 1;
	seed->packet[243] = 255;
	efi_dhcp4_packet *built = NULL;
	if (!require(dhcp->build(dhcp, seed, 0, NULL, 0, NULL, &built) ==
				     EFI_SUCCESS &&
			     built && built->length == 244,
		     "Dhcp4 builds a discover packet"))
		return false;
	efi_event tx_event = NULL;
	if (!create_event(&tx_event, "create Dhcp4 transmit-receive event"))
		return false;
	efi_dhcp4_transmit_receive_token tx = {
		.completion_event = tx_event,
		.remote_address = { .Addr = { 255, 255, 255, 255 } },
		.timeout_value = 2,
		.packet = built
	};
	efi_dhcp4_transmit_receive_token sync_tx = tx;
	sync_tx.completion_event = NULL;
	efi_status sync_tx_status = dhcp->transmit_receive(dhcp, &sync_tx);
	bool sync_tx_ok = require(sync_tx_status == EFI_SUCCESS &&
				  sync_tx.status == EFI_SUCCESS &&
				  sync_tx.response_count == 1 && sync_tx.response_list,
				  "Dhcp4 synchronous transmit-receive completes");
	if (sync_tx.response_list)
		(void)bs->free_pool(sync_tx.response_list);
	built->packet[242] = 7;
	efi_dhcp4_transmit_receive_token timeout_tx = tx;
	timeout_tx.completion_event = NULL;
	timeout_tx.timeout_value = 1;
	efi_status timeout_status = dhcp->transmit_receive(dhcp, &timeout_tx);
	bool timeout_ok = require(timeout_status == EFI_TIMEOUT &&
				  timeout_tx.status == EFI_TIMEOUT &&
				  !timeout_tx.response_count && !timeout_tx.response_list,
				  "Dhcp4 synchronous transmit-receive reports timeout");
	built->packet[242] = 1;
	if (!require(dhcp->transmit_receive(dhcp, &tx) == EFI_SUCCESS &&
			     wait_event(tx_event,
					"Dhcp4 transmit-receive completion") &&
			     tx.status == EFI_SUCCESS &&
			     tx.response_count == 1 && tx.response_list,
		     "Dhcp4 collects a DHCP offer"))
		return false;
	if (!require(bs->free_pool(tx.response_list) == EFI_SUCCESS &&
			     bs->free_pool(built) == EFI_SUCCESS &&
			     close_event(tx_event) == EFI_SUCCESS,
		     "free Dhcp4 exchange buffers"))
		return false;
	efi_event event = NULL;
	if (!create_event(&event, "create Dhcp4 completion event"))
		return false;
	if (!require(dhcp->start(dhcp, event) == EFI_SUCCESS &&
			     wait_event(event, "Dhcp4 completion"),
		     "Dhcp4 completes discovery"))
		return false;
	efi_dhcp4_mode_data mode = { 0 };
	if (!require(dhcp->get_mode_data(dhcp, &mode) == EFI_SUCCESS &&
			     mode.state == 4 &&
			     !memcmp(mode.client_address.Addr,
				     "\x0a\x00\x02\x0f", 4) &&
			     mode.reply_packet,
		     "Dhcp4 receives an ACK and exposes its lease"))
		return false;
	efi_handle dns_handle = NULL;
	efi_dns4_protocol *dns = NULL;
	efi_guid dns_guid = EFI_DNS4_PROTOCOL_GUID;
	if (!create_child(nic->dns4_binding, &dns_guid, &dns_handle,
			  (void **)&dns,
			  "create Dns4 child using DHCP settings"))
		return false;
	efi_dns4_config_data dns_config = { .use_default_setting = 1,
					    .protocol = 17 };
	if (!require(dns->configure(dns, &dns_config) == EFI_SUCCESS,
		     "Dns4 obtains the DNS server from the DHCP lease"))
		return false;
	if (!require(dns->configure(dns, NULL) == EFI_SUCCESS &&
			     destroy_child(nic->dns4_binding, dns_handle,
					   "destroy DHCP Dns4 child"),
		     "reset the DHCP Dns4 child"))
		return false;
	if (!require(bs->free_pool(mode.reply_packet) == EFI_SUCCESS &&
			     dhcp->configure(dhcp, &config) == EFI_SUCCESS,
		     "reconfigure bound Dhcp4"))
		return false;
	memset(&mode, 0, sizeof(mode));
	if (!require(dhcp->get_mode_data(dhcp, &mode) == EFI_SUCCESS &&
			     mode.state == 1 &&
			     !memcmp(mode.client_address.Addr, "\0\0\0\0", 4) &&
			     !mode.reply_packet,
		     "reconfigured Dhcp4 discards its old lease"))
		return false;
	if (!require(close_event(event) == EFI_SUCCESS &&
			     dhcp->stop(dhcp) == EFI_SUCCESS,
		     "stop Dhcp4 and release the cached reply"))
		return false;
	efi_status sync_start_status = dhcp->configure(dhcp, &config);
	if (sync_start_status == EFI_SUCCESS)
		sync_start_status = dhcp->start(dhcp, NULL);
	memset(&mode, 0, sizeof(mode));
	bool sync_start_ok = require(sync_start_status == EFI_SUCCESS &&
				     dhcp->get_mode_data(dhcp, &mode) == EFI_SUCCESS &&
				     mode.state == 4 && mode.reply_packet,
				     "Dhcp4 synchronous start completes");
	if (mode.reply_packet)
		(void)bs->free_pool(mode.reply_packet);
	if (sync_start_status == EFI_SUCCESS)
		(void)dhcp->stop(dhcp);
	bool already_started_ok = require(dhcp->configure(dhcp, &config) ==
					      EFI_SUCCESS &&
					  dhcp->start(dhcp, NULL) == EFI_SUCCESS &&
					  dhcp->start(dhcp, NULL) ==
						  EFI_ALREADY_STARTED,
					  "Dhcp4 reports already-started state");
	(void)dhcp->stop(dhcp);
	if (!sync_tx_ok || !sync_start_ok || !timeout_ok || !already_started_ok)
		return false;
	memset(&mode, 0, sizeof(mode));
	if (!require(dhcp->get_mode_data(dhcp, &mode) == EFI_SUCCESS &&
			     mode.state == 0 &&
			     !memcmp(mode.client_address.Addr, "\0\0\0\0", 4) &&
			     !mode.reply_packet,
		     "stopped Dhcp4 no longer exposes the previous lease"))
		return false;
	return destroy_child(nic->dhcp4_binding, handle, "destroy Dhcp4 child");
}

static bool test_dhcp4_renew(net_interface *nic)
{
	efi_handle handle = NULL;
	efi_dhcp4_protocol *dhcp = NULL;
	efi_guid guid = EFI_DHCP4_PROTOCOL_GUID;
	if (!create_child(nic->dhcp4_binding, &guid, &handle, (void **)&dhcp,
			  "create Dhcp4 renewal child"))
		return false;
	efi_dhcp4_config_data config = { 0 };
	efi_event event = NULL;
	if (!create_event(&event, "create Dhcp4 renewal event") ||
	    !require(dhcp->configure(dhcp, &config) == EFI_SUCCESS &&
			     dhcp->start(dhcp, event) == EFI_SUCCESS &&
			     wait_event(event, "Dhcp4 renewal acquisition"),
		     "acquire Dhcp4 renewal lease"))
		return false;
	if (!require(dhcp->renew_rebind(dhcp, 1, event) == EFI_SUCCESS &&
			     wait_event(event, "Dhcp4 rebind completion"),
		     "Dhcp4 rebinds the lease"))
		return false;
	if (!require(dhcp->renew_rebind(dhcp, 0, NULL) == EFI_SUCCESS,
		     "Dhcp4 supports synchronous lease renewal"))
		return false;
	efi_dhcp4_mode_data mode = { 0 };
	if (!require(dhcp->get_mode_data(dhcp, &mode) == EFI_SUCCESS &&
			     mode.state == 4 && mode.reply_packet,
		     "Dhcp4 retains a renewed lease"))
		return false;
	if (!require(bs->free_pool(mode.reply_packet) == EFI_SUCCESS &&
			     dhcp->release(dhcp) == EFI_SUCCESS,
		     "Dhcp4 releases the lease"))
		return false;
	memset(&mode, 0, sizeof(mode));
	if (!require(dhcp->get_mode_data(dhcp, &mode) == EFI_SUCCESS &&
			     mode.state == 1 && !mode.reply_packet,
		     "Dhcp4 release clears the lease"))
		return false;
	return close_event(event) == EFI_SUCCESS &&
	       destroy_child(nic->dhcp4_binding, handle,
			     "destroy Dhcp4 renewal child");
}

static bool test_mnp(net_interface *nic)
{
	efi_handle handle = NULL;
	efi_managed_network_protocol *mnp = NULL;
	efi_guid guid = EFI_MANAGED_NETWORK_PROTOCOL_GUID;
	if (!create_child(nic->mnp_binding, &guid, &handle, (void **)&mnp,
			  "create Managed Network child"))
		return false;
	efi_managed_network_config_data config = {
		.protocol_type_filter = 0x0806,
		.enable_unicast_receive = 1,
		.enable_broadcast_receive = 1
	};
	if (!require(mnp->configure(mnp, &config) == EFI_SUCCESS,
		     "configure Managed Network"))
		return false;
	efi_event receive_event = NULL, send_event = NULL;
	if (!create_event(&receive_event,
			  "create Managed Network receive event") ||
	    !create_event(&send_event, "create Managed Network send event"))
		return false;
	efi_managed_network_completion_token rx = { .event = receive_event };
	if (!require(mnp->receive(mnp, &rx) == EFI_SUCCESS,
		     "queue Managed Network receive"))
		return false;
	efi_managed_network_completion_token duplicate = {
		.event = receive_event
	};
	if (!require(mnp->receive(mnp, &rx) == EFI_ACCESS_DENIED &&
			     mnp->receive(mnp, &duplicate) == EFI_ACCESS_DENIED,
		     "Managed Network rejects duplicate tokens and events"))
		return false;
	uint8_t arp[28] = { 0, 1, 8, 0, 6, 4, 0, 1 };
	memcpy(arp + 8, nic->snp->mode->cur_addr.Addr, 6);
	memcpy(arp + 14, "\x0a\x00\x02\x0f", 4);
	memcpy(arp + 24, "\x0a\x00\x02\x02", 4);
	efi_mac_address destination = { { 255, 255, 255, 255, 255, 255 } };
	efi_managed_network_transmit_data data = {
		.destination_address = &destination,
		.protocol_type = 0x0806,
		.data_length = sizeof(arp),
		.fragment_count = 1,
		.fragment_table = { { .fragment_length = sizeof(arp),
				      .fragment_buffer = arp } }
	};
	efi_managed_network_completion_token tx = { .event = send_event,
						    .packet.tx_data = &data };
	if (!require(mnp->transmit(mnp, &tx) == EFI_SUCCESS &&
			     wait_event(send_event,
					"Managed Network transmit") &&
			     tx.status == EFI_SUCCESS &&
			     wait_event(receive_event,
					"Managed Network ARP receive") &&
			     rx.status == EFI_SUCCESS && rx.packet.rx_data &&
			     rx.packet.rx_data->protocol_type == 0x0806,
		     "Managed Network transmits ARP and receives a reply"))
		return false;
	efi_managed_network_receive_data *delivered = rx.packet.rx_data;
	efi_event recycle = delivered->recycle_event;
	if (!require(mnp->configure(mnp, NULL) == EFI_SUCCESS &&
			     delivered->protocol_type == 0x0806 &&
			     bs->signal_event(recycle) == EFI_SUCCESS &&
			     mnp->configure(mnp, &config) == EFI_SUCCESS,
		     "Managed Network delivered data survives reset until recycle"))
		return false;
	uint8_t frame[42];
	memset(frame, 255, 6);
	memcpy(frame + 6, nic->snp->mode->cur_addr.Addr, 6);
	frame[12] = 8;
	frame[13] = 6;
	memcpy(frame + 14, arp, sizeof(arp));
	data.destination_address = NULL;
	data.header_length = 14;
	data.data_length = sizeof(arp);
	data.fragment_table[0].fragment_length = sizeof(frame);
	data.fragment_table[0].fragment_buffer = frame;
	if (!require(
		    mnp->transmit(mnp, &tx) == EFI_SUCCESS &&
			    wait_event(send_event,
				       "Managed Network raw transmit") &&
			    tx.status == EFI_SUCCESS,
		    "Managed Network accepts a caller-supplied Ethernet header"))
		return false;
	uint8_t partial[40];
	memcpy(partial, frame, 12);
	memcpy(partial + 12, arp, sizeof(arp));
	data.header_length = 12;
	data.fragment_table[0].fragment_length = sizeof(partial);
	data.fragment_table[0].fragment_buffer = partial;
	if (!require(mnp->transmit(mnp, &tx) == EFI_SUCCESS &&
			     wait_event(
				     send_event,
				     "Managed Network partial header transmit") &&
			     tx.status == EFI_SUCCESS,
		     "Managed Network accepts a partial Ethernet header"))
		return false;
	if (!require(mnp->configure(mnp, NULL) == EFI_SUCCESS &&
			     mnp->configure(mnp, &config) == EFI_SUCCESS,
		     "reset Managed Network before outgoing frame test"))
		return false;
	memset(&rx, 0, sizeof(rx));
	rx.event = receive_event;
	if (!require(mnp->receive(mnp, &rx) == EFI_SUCCESS,
		     "queue Managed Network outgoing frame test"))
		return false;
	efi_handle arp_handle = NULL;
	efi_arp_protocol *arp_protocol = NULL;
	efi_guid arp_guid = EFI_ARP_PROTOCOL_GUID;
	if (!create_child(nic->arp_binding, &arp_guid, &arp_handle,
			  (void **)&arp_protocol,
			  "create ARP child for outgoing frame test"))
		return false;
	uint8_t station[4] = { 10, 0, 2, 15 }, target[4] = { 10, 0, 2, 222 },
		hardware[6] = { 0 };
	efi_arp_config_data arp_config = { .sw_address_type = 0x0800,
					   .sw_address_length = 4,
					   .station_address = station };
	if (!require(arp_protocol->configure(arp_protocol, &arp_config) ==
				     EFI_SUCCESS &&
			     arp_protocol->request(arp_protocol, target, NULL,
						   hardware) == EFI_NOT_READY,
		     "send ARP request for outgoing frame test"))
		return false;
	bs->stall(100000);
	(void)mnp->poll(mnp);
	if (!require(bs->check_event(receive_event) == EFI_NOT_READY,
		     "Managed Network ignores outgoing ARP frames"))
		return false;
	if (!require(mnp->cancel(mnp, &rx) == EFI_SUCCESS &&
			     destroy_child(nic->arp_binding, arp_handle,
					   "destroy outgoing frame ARP child"),
		     "cancel outgoing frame test"))
		return false;
	if (!require(close_event(receive_event) == EFI_SUCCESS &&
			     close_event(send_event) == EFI_SUCCESS &&
			     mnp->configure(mnp, NULL) == EFI_SUCCESS,
		     "reset Managed Network"))
		return false;
	return destroy_child(nic->mnp_binding, handle,
			     "destroy Managed Network child");
}

static bool test_dns4(net_interface *nic)
{
	efi_handle handle = NULL;
	efi_dns4_protocol *dns = NULL;
	efi_guid guid = EFI_DNS4_PROTOCOL_GUID;
	if (!create_child(nic->dns4_binding, &guid, &handle, (void **)&dns,
			  "create Dns4 child"))
		return false;
	efi_dns4_config_data config = { .use_default_setting = 1,
					.protocol = 17,
					.retry_count = 2,
					.retry_interval = 2 };
	if (!require(dns->configure(dns, &config) == EFI_SUCCESS,
		     "configure Dns4"))
		return false;
	efi_dns4_completion_token invalid = { .event = (void *)(uintn_t)1,
					      .status = EFI_DEVICE_ERROR };
	char16 invalid_name[] = u"example.com";
	if (!require(dns->host_name_to_ip(dns, invalid_name, &invalid) !=
				     EFI_SUCCESS &&
			     invalid.status == EFI_DEVICE_ERROR,
		     "Dns4 preserves token on invalid event"))
		return false;
	efi_event event = NULL;
	if (!create_event(&event, "create Dns4 completion event"))
		return false;
	efi_dns4_completion_token token = { .event = event };
	char16 name[] = u"example.com";
	if (!require(dns->host_name_to_ip(dns, name, &token) == EFI_SUCCESS &&
			     wait_event(event, "Dns4 query completion") &&
			     token.status == EFI_SUCCESS &&
			     token.response.host_to_addr &&
			     token.response.host_to_addr->ip_count &&
			     token.response.host_to_addr->ip_list,
		     "Dns4 resolves an A record"))
		return false;
	if (!require(bs->free_pool(token.response.host_to_addr->ip_list) ==
				     EFI_SUCCESS &&
			     bs->free_pool(token.response.host_to_addr) ==
				     EFI_SUCCESS,
		     "free Dns4 query result"))
		return false;
	char16 absent[] = u"nonexistent.invalid";
	memset(&token, 0, sizeof(token));
	token.event = event;
	if (!require(dns->host_name_to_ip(dns, absent, &token) == EFI_SUCCESS &&
			     wait_event(event,
					"Dns4 missing name completion") &&
			     token.status == EFI_NOT_FOUND &&
			     !token.response.host_to_addr,
		     "Dns4 completes NXDOMAIN as not found"))
		return false;
	memset(&token, 0, sizeof(token));
	token.event = event;
	if (!require(dns->configure(dns, NULL) == EFI_SUCCESS,
			     "reset Dns4 before cancellation"))
		return false;
	efi_ipv4_address blackhole = { .Addr = { 10, 0, 2, 254 } };
	config.dns_server_list = &blackhole;
	config.dns_server_list_count = 1;
	if (!require(dns->configure(dns, &config) == EFI_SUCCESS,
			     "configure Dns4 cancellation server"))
		return false;
	if (!require(dns->host_name_to_ip(dns, absent, &token) == EFI_SUCCESS &&
			     dns->cancel(dns, &token) == EFI_SUCCESS &&
			     wait_event(event, "Dns4 cancel completion") &&
			     token.status == EFI_ABORTED,
		     "Dns4 cancels a pending query"))
		return false;
	if (!require(close_event(event) == EFI_SUCCESS &&
			     dns->configure(dns, NULL) == EFI_SUCCESS,
		     "reset Dns4"))
		return false;
	return destroy_child(nic->dns4_binding, handle, "destroy Dns4 child");
}

static bool check_route(const efi_ip4_mode_data*mode,bool expected,
	const efi_ipv4_address*subnet,const efi_ipv4_address*mask,
	const efi_ipv4_address*gateway,const char*message){
	if(mode->route_count&&!mode->route_table)
		return require(false,"route count has no route table");
	bool found=false;
	for(uintn_t index=0;index<mode->route_count;index++){
		const efi_ip4_route_table*route=&mode->route_table[index];
		if(!memcmp(route->subnet_address.Addr,subnet->Addr,4)&&
			!memcmp(route->subnet_mask.Addr,mask->Addr,4)&&
			!memcmp(route->gateway_address.Addr,gateway->Addr,4))
			found=true;
	}
	if(mode->route_table&&bs->free_pool(mode->route_table)!=EFI_SUCCESS)
		return require(false,"free the caller-owned route table");
	return require(found==expected,message);
}

static bool test_udp4(net_interface*nic){
	efi_guid protocol_guid=EFI_UDP4_PROTOCOL_GUID;
	efi_handle handle=0;
	efi_udp4_protocol*udp=NULL;
	if(!create_child(nic->udp4_binding,&protocol_guid,&handle,(void**)&udp,
		"create a Udp4 child"))return false;
	if(!require(nic->tcp4_binding->destroy_child(nic->tcp4_binding,handle)==EFI_UNSUPPORTED,
		"Network DestroyChild rejects a valid child from another service binding"))return false;
	efi_udp4_config_data config={
		.accept_broadcast=1,
		.receive_timeout=1000,
		.transmit_timeout=1000,
		.use_default_address=0,
		.station_address={.Addr={10,0,2,15}},
		.subnet_mask={.Addr={255,255,255,0}},
		.station_port=NET_UDP_PORT,
		.remote_address={.Addr={10,0,2,2}},
		.remote_port=NET_UDP_PORT,
	};
	if(!require(udp->configure(udp,&config)==EFI_SUCCESS,"Udp4 configures a connected session"))return false;
	efi_ip4_mode_data udp_mode={0};
	if(!require(udp->get_mode_data(udp,NULL,&udp_mode,NULL,NULL)==EFI_SUCCESS,
		"Udp4 reports mode data before route addition"))return false;
	if(!check_route(&udp_mode,false,
		&(efi_ipv4_address){.Addr={192,0,2,0}},
		&(efi_ipv4_address){.Addr={255,255,255,0}},
		&(efi_ipv4_address){.Addr={10,0,2,2}},
		"Udp4 does not report the test route before route addition"))return false;
	if(!require(udp->routes(udp,0,
		&(efi_ipv4_address){.Addr={192,0,2,0}},
		&(efi_ipv4_address){.Addr={255,255,255,0}},
		&(efi_ipv4_address){.Addr={10,0,2,2}})==EFI_SUCCESS,
		"Udp4 adds a test route"))return false;
	efi_ip4_mode_data udp_routes={0};
	if(!require(udp->get_mode_data(udp,NULL,&udp_routes,NULL,NULL)==EFI_SUCCESS&&
		udp_routes.route_count>0&&udp_routes.route_table!=NULL,
		"Udp4 returns a nonempty route table"))return false;
	if(!check_route(&udp_routes,true,
		&(efi_ipv4_address){.Addr={192,0,2,0}},
		&(efi_ipv4_address){.Addr={255,255,255,0}},
		&(efi_ipv4_address){.Addr={10,0,2,2}},
		"Udp4 route table retains the added route"))return false;
	if(!require(udp->routes(udp,1,
		&(efi_ipv4_address){.Addr={192,0,2,0}},
		&(efi_ipv4_address){.Addr={255,255,255,0}},
		&(efi_ipv4_address){.Addr={10,0,2,2}})==EFI_SUCCESS,
		"Udp4 deletes the test route"))return false;
	if(!require(udp->receive(udp,&(efi_udp4_completion_token){.event=NULL})==EFI_INVALID_PARAMETER,
		"Udp4 rejects a receive token without an event"))return false;
	if(!require(udp->transmit(udp,&(efi_udp4_completion_token){.event=NULL})==EFI_INVALID_PARAMETER,
		"Udp4 rejects a transmit token without an event"))return false;
	if(!require(udp->groups(udp,1,&(efi_ipv4_address){.Addr={224,0,0,1}})==EFI_UNSUPPORTED,
		"Udp4 reports unsupported multicast groups"))return false;
	if(!require(udp->routes(udp,0,NULL,NULL,NULL)==EFI_INVALID_PARAMETER,
		"Udp4 rejects a route update without arguments"))return false;
	efi_udp4_transmit_data bad_tx={.data_length=1,.fragment_count=1,
		.fragment_table[0]={.fragment_length=0,.fragment_buffer=NULL}};
	efi_event bad_tx_event=NULL;
	if(!create_event(&bad_tx_event,"create a Udp4 invalid transmit event"))return false;
	efi_udp4_completion_token bad_tx_token={.event=bad_tx_event,.packet={.tx_data=&bad_tx}};
	efi_status bad_tx_status=udp->transmit(udp,&bad_tx_token);
	close_event(bad_tx_event);
	if(!require(bad_tx_status==EFI_INVALID_PARAMETER,
		"Udp4 rejects a zero-length fragment"))return false;
	uint8_t send_buffer[64]={0};
	efi_udp4_session_data session={
		.source_address={.Addr={10,0,2,15}},
		.source_port=NET_UDP_PORT,
		.destination_address={.Addr={10,0,2,2}},
		.destination_port=NET_UDP_PORT,
	};
	efi_udp4_transmit_data transmit_data;
	memset(&transmit_data,0,sizeof(transmit_data));
	const char udp_message[]="efi-net-udp";
	memcpy(send_buffer,udp_message,sizeof(udp_message));
	transmit_data.udp_session_data=&session;
	transmit_data.data_length=sizeof(udp_message);
	transmit_data.fragment_count=1;
	transmit_data.fragment_table[0].fragment_length=sizeof(udp_message);
	transmit_data.fragment_table[0].fragment_buffer=send_buffer;
	efi_event receive_event=NULL,transmit_event=NULL;
	if(!create_event(&receive_event,"create a Udp4 receive event"))return false;
	if(!create_event(&transmit_event,"create a Udp4 transmit event")){
		close_event(receive_event);
		return false;
	}
	efi_udp4_completion_token receive_token={.event=receive_event,};
	efi_udp4_completion_token transmit_token={.event=transmit_event,};
	transmit_token.packet.tx_data=&transmit_data;
	efi_status receive_status=udp->receive(udp,&receive_token);
	if(receive_status!=EFI_SUCCESS||udp->transmit(udp,&transmit_token)!=EFI_SUCCESS){
		close_event(receive_event);
		close_event(transmit_event);
		return require(false,"Udp4 starts receive and transmit");
	}
	bool received=wait_event(receive_event,"Udp4 receive completion");
	bool transmitted=wait_event(transmit_event,"Udp4 transmit completion");
	close_event(receive_event);
	close_event(transmit_event);
	if(!received||!transmitted)return false;
	efi_udp4_receive_data*received_data=receive_token.packet.rx_data;
	bool valid=receive_token.status==EFI_SUCCESS&&transmit_token.status==EFI_SUCCESS&&
		received_data&&received_data->fragment_count==1&&
		received_data->data_length==sizeof(udp_message)&&
		!memcmp(received_data->fragment_table[0].fragment_buffer,udp_message,
			sizeof(udp_message))&&
		received_data->udp_session.source_port==NET_UDP_PORT&&
		!memcmp(received_data->udp_session.source_address.Addr,config.remote_address.Addr,4)&&
		!memcmp(received_data->udp_session.destination_address.Addr,config.station_address.Addr,4);
	if(!require(valid,"Udp4 echoes its payload through the host listener"))return false;
	if(received_data->recycle_signal)
		bs->signal_event((efi_event)received_data->recycle_signal);

	efi_event malformed_event=NULL;
	if(!create_event(&malformed_event,"create a Udp4 malformed-transmit event"))return false;
	efi_udp4_completion_token malformed={.event=malformed_event,};
	efi_udp4_transmit_data malformed_data=transmit_data;
	malformed_data.fragment_table[0].fragment_length-=4;
	malformed.packet.tx_data=&malformed_data;
	efi_status status=udp->transmit(udp,&malformed);
	close_event(malformed_event);
	if(!require(status==EFI_INVALID_PARAMETER,
		"Udp4 rejects a fragment table that does not cover the data length"))return false;

	efi_event first_event=NULL,second_event=NULL;
	if(!create_event(&first_event,"create a first queued Udp4 receive event"))return false;
	if(!create_event(&second_event,"create a second queued Udp4 receive event")){
		close_event(first_event);
		return false;
	}
	efi_udp4_completion_token first={.event=first_event,},second={.event=second_event,};
	if(udp->receive(udp,&first)!=EFI_SUCCESS||udp->receive(udp,&second)!=EFI_SUCCESS){
		close_event(first_event);
		close_event(second_event);
		return require(false,"Udp4 queues several receive tokens");
	}
	const char first_message[]="efi-net-udp-one",second_message[]="efi-net-udp-two";
	const char*messages[2]={first_message,second_message};
	const size_t message_lengths[2]={sizeof(first_message),sizeof(second_message)};
	for(size_t i=0;i<2;i++){
		memcpy(send_buffer,messages[i],message_lengths[i]);
		transmit_data.data_length=message_lengths[i];
		transmit_data.fragment_table[0].fragment_length=message_lengths[i];
		efi_event event=NULL;
		if(!create_event(&event,"create a queued Udp4 transmit event")){
			close_event(first_event);
			close_event(second_event);
			return false;
		}
		efi_udp4_completion_token token={.event=event,};
		token.packet.tx_data=&transmit_data;
		if(udp->transmit(udp,&token)!=EFI_SUCCESS||
			!wait_event(event,"queued Udp4 transmit completion")){
			close_event(event);
			close_event(first_event);
			close_event(second_event);
			return false;
		}
		close_event(event);
	}
	bool first_done=wait_event(first_event,"first queued Udp4 receive completion");
	bool second_done=wait_event(second_event,"second queued Udp4 receive completion");
	close_event(first_event);
	close_event(second_event);
	if(!first_done||!second_done)return false;
	efi_udp4_receive_data*queued[2]={first.packet.rx_data,second.packet.rx_data};
	bool matched[2]={false,false};
	for(size_t i=0;i<2;i++){
		if(!queued[i]||first.status!=EFI_SUCCESS||second.status!=EFI_SUCCESS){
			return require(false,"queued Udp4 receives report success");
		}
		for(size_t j=0;j<2;j++)
			if(queued[i]->data_length==message_lengths[j]&&
				!memcmp(queued[i]->fragment_table[0].fragment_buffer,
					messages[j],message_lengths[j]))matched[j]=true;
	}
	if(!require(matched[0]&&matched[1],
		"queued Udp4 receives keep each completed datagram intact"))return false;
	for(size_t i=0;i<2;i++)
		if(queued[i]->recycle_signal)
			bs->signal_event((efi_event)queued[i]->recycle_signal);

	efi_event cancel_event=NULL,cancel_rest_event=NULL;
	if(!create_event(&cancel_event,"create a cancellable Udp4 receive event"))return false;
	if(!create_event(&cancel_rest_event,"create a second cancellable Udp4 receive event")){
		close_event(cancel_event);
		return false;
	}
	efi_udp4_completion_token cancel_token={.event=cancel_event,};
	efi_udp4_completion_token cancel_rest={.event=cancel_rest_event,};
	if(udp->receive(udp,&cancel_token)!=EFI_SUCCESS||
		udp->receive(udp,&cancel_rest)!=EFI_SUCCESS||
		udp->cancel(udp,&cancel_token)!=EFI_SUCCESS){
		close_event(cancel_event);
		close_event(cancel_rest_event);
		return require(false,"Udp4 Cancel aborts the named pending token");
	}
	bool cancelled=wait_event(cancel_event,"Udp4 cancel completion");
	if(!require(cancelled&&cancel_token.status==EFI_ABORTED,
		"Udp4 completion reports EFI_ABORTED after Cancel")){
		close_event(cancel_event);
		close_event(cancel_rest_event);
		return false;
	}
	close_event(cancel_event);
	if(!require(udp->cancel(udp,NULL)==EFI_SUCCESS,
		"Udp4 Cancel(NULL) aborts every remaining token")){
		close_event(cancel_rest_event);
		return false;
	}
	bool rest_cancelled=wait_event(cancel_rest_event,"Udp4 Cancel(NULL) completion");
	close_event(cancel_rest_event);
	if(!require(rest_cancelled&&cancel_rest.status==EFI_ABORTED,
		"Udp4 Cancel(NULL) completes its remaining token with EFI_ABORTED"))return false;

	if(!require(udp->configure(udp,NULL)==EFI_SUCCESS,
		"Udp4 Configure(NULL) resets the session"))return false;
	if(!require(udp->configure(udp,&config)==EFI_SUCCESS,
		"Udp4 reconfigures after Configure(NULL)"))return false;
	if(!require(udp->configure(udp,&config)==EFI_ALREADY_STARTED,
		"Udp4 rejects reconfiguration of a configured session"))return false;


	efi_event pending_event=NULL;
	if(!create_event(&pending_event,"create a pending Udp4 receive event"))return false;
	efi_udp4_completion_token pending={.event=pending_event,};
	if(udp->receive(udp,&pending)!=EFI_SUCCESS){
		close_event(pending_event);
		return require(false,"Udp4 accepts a receive that will be torn down");
	}
	if(!destroy_child(nic->udp4_binding,handle,
		"destroy a Udp4 child with a pending token")){
		close_event(pending_event);
		return false;
	}
	bool aborted=wait_event(pending_event,"Udp4 teardown completion");
	close_event(pending_event);
	return require(aborted&&pending.status==EFI_ABORTED,
		"Udp4 teardown completes pending tokens with EFI_ABORTED");
}

static bool test_tcp4(net_interface*nic){
	efi_guid protocol_guid=EFI_TCP4_PROTOCOL_GUID;
	efi_handle handle=0;
	efi_tcp4_protocol*tcp=NULL;
	if(!create_child(nic->tcp4_binding,&protocol_guid,&handle,(void**)&tcp,
		"create a Tcp4 child"))return false;
	efi_tcp4_config_data config={
		.time_to_live=64,
		.access_point={
			.use_default_address=0,
			.station_address={.Addr={10,0,2,15}},
			.subnet_mask={.Addr={255,255,255,0}},
			.remote_address={.Addr={10,0,2,2}},
			.remote_port=NET_TCP_PORT,
			.active_flag=1,
		},
	};
	if(!require(tcp->configure(tcp,&config)==EFI_SUCCESS,"Tcp4 configures an active connection"))return false;
	if(!require(tcp->routes(tcp,0,
		&(efi_ipv4_address){.Addr={198,51,100,0}},
		&(efi_ipv4_address){.Addr={255,255,255,0}},
		&(efi_ipv4_address){.Addr={10,0,2,2}})==EFI_SUCCESS,
		"Tcp4 adds a test route"))return false;
	efi_tcp4_connection_state tcp_state;
	efi_tcp4_config_data tcp_mode;
	efi_ip4_mode_data tcp_routes={0};
	if(!require(tcp->get_mode_data(tcp,&tcp_state,&tcp_mode,&tcp_routes,NULL,NULL)==EFI_SUCCESS&&
		tcp_routes.route_count>0&&tcp_routes.route_table!=NULL,
		"Tcp4 returns a nonempty route table"))return false;
	if(!check_route(&tcp_routes,true,
		&(efi_ipv4_address){.Addr={198,51,100,0}},
		&(efi_ipv4_address){.Addr={255,255,255,0}},
		&(efi_ipv4_address){.Addr={10,0,2,2}},
		"Tcp4 route table retains the added route"))return false;
	if(!require(tcp->routes(tcp,1,
		&(efi_ipv4_address){.Addr={198,51,100,0}},
		&(efi_ipv4_address){.Addr={255,255,255,0}},
		&(efi_ipv4_address){.Addr={10,0,2,2}})==EFI_SUCCESS,
		"Tcp4 deletes the test route"))return false;
	if(!require(tcp->receive(tcp,&(efi_tcp4_io_token){.completion_token={.event=NULL}})==EFI_INVALID_PARAMETER,
		"Tcp4 rejects a receive token without an event"))return false;
	if(!require(tcp->routes(tcp,0,NULL,NULL,NULL)==EFI_INVALID_PARAMETER,
		"Tcp4 rejects a route update without arguments"))return false;
	efi_event connect_event=NULL;
	if(!create_event(&connect_event,"create a Tcp4 connect event"))return false;
	efi_tcp4_connection_token connect_token={.completion_token={.event=connect_event,}};
	efi_status status=tcp->connect(tcp,&connect_token);
	if(status!=EFI_SUCCESS||!wait_event(connect_event,"Tcp4 connect completion")){
		close_event(connect_event);
		return require(false,"Tcp4 connects to the host listener");
	}
	close_event(connect_event);
	if(!require(connect_token.completion_token.status==EFI_SUCCESS,"Tcp4 connection status is success"))
		return false;
	uint8_t send_buffer[64]={0},receive_buffer[64]={0};
	const char tcp_message[]="efi-net-tcp";
	memcpy(send_buffer,tcp_message,sizeof(tcp_message));
	efi_tcp4_transmit_data transmit_data={
		.push=1,
		.data_length=sizeof(tcp_message),
		.fragment_count=1,
		.fragment_table[0].fragment_length=sizeof(tcp_message),
		.fragment_table[0].fragment_buffer=send_buffer,
	};
	efi_tcp4_receive_data receive_data={
		.fragment_count=1,
		.fragment_table[0].fragment_length=8,
		.fragment_table[0].fragment_buffer=receive_buffer,
	};
	efi_event transmit_event=NULL,receive_event=NULL;
	if(!create_event(&transmit_event,"create a Tcp4 transmit event"))return false;
	if(!create_event(&receive_event,"create a Tcp4 receive event")){
		close_event(transmit_event);
		return false;
	}
	efi_tcp4_io_token transmit_token={.completion_token={.event=transmit_event,}};
	efi_tcp4_io_token receive_token={.completion_token={.event=receive_event,}};
	transmit_token.packet.tx_data=&transmit_data;
	receive_token.packet.rx_data=&receive_data;
	if(tcp->transmit(tcp,&transmit_token)!=EFI_SUCCESS||tcp->receive(tcp,&receive_token)!=EFI_SUCCESS){
		close_event(transmit_event);
		close_event(receive_event);
		return require(false,"Tcp4 starts transmit and receive");
	}
	bool transmitted=wait_event(transmit_event,"Tcp4 transmit completion");
	bool received=wait_event(receive_event,"Tcp4 receive completion");
	close_event(transmit_event);
	close_event(receive_event);
	if(!transmitted||!received)return false;
	bool valid=transmit_token.completion_token.status==EFI_SUCCESS&&
		receive_token.completion_token.status==EFI_SUCCESS&&
		receive_data.data_length==8&&
		!memcmp(receive_buffer,tcp_message,8);
	if(!require(valid,"Tcp4 fills a receive fragment no larger than its capacity"))return false;
	efi_event rest_event=NULL;
	if(!create_event(&rest_event,"create a Tcp4 remainder receive event"))return false;
	efi_tcp4_receive_data rest_data={
		.fragment_count=1,
		.fragment_table[0].fragment_length=sizeof(receive_buffer)-8,
		.fragment_table[0].fragment_buffer=receive_buffer+8,
	};
	efi_tcp4_io_token rest_token={.completion_token={.event=rest_event,}};
	rest_token.packet.rx_data=&rest_data;
	if(tcp->receive(tcp,&rest_token)!=EFI_SUCCESS||
		!wait_event(rest_event,"Tcp4 remainder receive completion")){
		close_event(rest_event);
		return false;
	}
	close_event(rest_event);
	valid=rest_token.completion_token.status==EFI_SUCCESS&&
		rest_data.data_length==sizeof(tcp_message)-8&&
		!memcmp(receive_buffer+8,tcp_message+8,sizeof(tcp_message)-8);
	if(!require(valid,"Tcp4 delivers the rest of the payload in a second fragment"))return false;
	efi_event fin_event=NULL;
	if(!create_event(&fin_event,"create a Tcp4 peer-FIN event"))return false;
	efi_tcp4_receive_data fin_data={
		.fragment_count=1,
		.fragment_table[0].fragment_length=sizeof(receive_buffer),
		.fragment_table[0].fragment_buffer=receive_buffer,
	};
	efi_tcp4_io_token fin_token={.completion_token={.event=fin_event,}};
	fin_token.packet.rx_data=&fin_data;
	if(tcp->receive(tcp,&fin_token)!=EFI_SUCCESS||
		!wait_event(fin_event,"Tcp4 peer-FIN completion")){
		close_event(fin_event);
		return false;
	}
	close_event(fin_event);
	if(!require(fin_token.completion_token.status==EFI_CONNECTION_FIN&&
		!fin_data.data_length,"Tcp4 reports an orderly peer FIN"))return false;
	efi_event malformed_event=NULL;
	if(!create_event(&malformed_event,"create a Tcp4 malformed-transmit event"))return false;
	efi_tcp4_transmit_data malformed_data=transmit_data;
	malformed_data.fragment_table[0].fragment_length-=2;
	efi_tcp4_io_token malformed_token={.completion_token={.event=malformed_event,}};
	malformed_token.packet.tx_data=&malformed_data;
	status=tcp->transmit(tcp,&malformed_token);
	close_event(malformed_event);
	if(!require(status==EFI_INVALID_PARAMETER,
		"Tcp4 rejects a fragment table that does not cover the data length"))return false;
	efi_event malformed_rx_event=NULL;
	if(!create_event(&malformed_rx_event,"create a Tcp4 malformed-receive event"))return false;
	efi_tcp4_receive_data malformed_rx={
		.data_length=123,
		.fragment_count=77,
	};
	efi_tcp4_io_token malformed_rx_token={.completion_token={.event=malformed_rx_event}};
	malformed_rx_token.packet.rx_data=&malformed_rx;
	status=tcp->receive(tcp,&malformed_rx_token);
	bool malformed_rx_done=status==EFI_SUCCESS&&wait_event(malformed_rx_event,
		"Tcp4 malformed-receive completion");
	close_event(malformed_rx_event);
	if(!require(malformed_rx_done&&
		malformed_rx_token.completion_token.status==EFI_INVALID_PARAMETER&&
		!malformed_rx.data_length&&!malformed_rx.fragment_count,
		"Tcp4 publishes zero output fields for a malformed receive"))return false;
	efi_event close_event_handle=NULL;
	if(!create_event(&close_event_handle,"create a Tcp4 close event"))return false;
	efi_tcp4_close_token close_token={.completion_token={.event=close_event_handle,}};
	status=tcp->close(tcp,&close_token);
	if(status!=EFI_SUCCESS||!wait_event(close_event_handle,"Tcp4 close completion")){
		close_event(close_event_handle);
		return require(false,"Tcp4 closes the connection");
	}
	close_event(close_event_handle);
	if(!require(close_token.completion_token.status==EFI_SUCCESS,"Tcp4 close status is success"))
		return false;
	if(!require(tcp->configure(tcp,NULL)==EFI_SUCCESS,
		"Tcp4 Configure(NULL) resets the connection"))return false;
	if(!require(tcp->configure(tcp,&config)==EFI_SUCCESS,
		"Tcp4 reconfigures after Configure(NULL)"))return false;
	if(!require(tcp->configure(tcp,&config)==EFI_ALREADY_STARTED,
		"Tcp4 rejects reconfiguration of a configured instance"))return false;
	if(!require(tcp->configure(tcp,NULL)==EFI_SUCCESS,
		"Tcp4 Configure(NULL) clears the test connection"))return false;
	return destroy_child(nic->tcp4_binding,handle,"destroy the Tcp4 child");
}

static uint16_t ip_checksum(const void*data,size_t length){
	const uint8_t*bytes=data;
	uint32_t sum=0;
	for(size_t i=0;i+1<length;i+=2)sum+=(uint32_t)(bytes[i]<<8)|bytes[i+1];
	if(length&1)sum+=bytes[length-1]<<8;
	while(sum>>16)sum=(sum&0xffff)+(sum>>16);
	return (uint16_t)~sum;
}

static bool test_ip4(net_interface*nic){
	efi_guid protocol_guid=EFI_IP4_PROTOCOL_GUID;
	efi_handle handle=0;
	efi_ip4_protocol*ip4=NULL;
	if(!create_child(nic->ip4_binding,&protocol_guid,&handle,(void**)&ip4,
		"create an Ip4 child"))return false;
	efi_ip4_config_data config={
		.default_protocol=1,
		.accept_broadcast=1,
		.use_default_address=0,
		.station_address={.Addr={10,0,2,15}},
		.subnet_mask={.Addr={255,255,255,0}},
		.time_to_live=64,
	};
	if(!require(ip4->configure(ip4,&config)==EFI_SUCCESS,"Ip4 configures raw ICMP transport"))return false;
	uint8_t icmp[32]={0};
	const char marker[]="efi-net-icmp";
	icmp[0]=8;
	icmp[1]=0;
	icmp[4]=0x12;
	icmp[5]=0x34;
	icmp[6]=0x00;
	icmp[7]=0x01;
	memcpy(icmp+8,marker,sizeof(marker));
	uint16_t checksum=ip_checksum(icmp,sizeof(icmp));
	icmp[2]=(uint8_t)(checksum>>8);
	icmp[3]=(uint8_t)checksum;
	efi_ip4_transmit_data transmit_data={
		.destination_address={.Addr={10,0,2,2}},
		.total_data_length=sizeof(icmp),
		.fragment_count=1,
		.fragment_table[0].fragment_length=sizeof(icmp),
		.fragment_table[0].fragment_buffer=icmp,
	};
	efi_event transmit_event=NULL;
	if(!create_event(&transmit_event,"create an Ip4 transmit event"))return false;
	efi_ip4_completion_token transmit_token={.event=transmit_event,};
	transmit_token.packet.tx_data=&transmit_data;
	bool received_echo_reply=false;
	efi_status transmit_status=ip4->transmit(ip4,&transmit_token);
	if(transmit_status!=EFI_SUCCESS||!wait_event(transmit_event,"Ip4 transmit completion")){
		close_event(transmit_event);
		return require(false,"Ip4 transmits an ICMP echo request");
	}
	close_event(transmit_event);
	if(!require(transmit_token.status==EFI_SUCCESS,"Ip4 transmit status is success"))return false;
	for(unsigned attempt=0;attempt<2&&!received_echo_reply;attempt++){
		efi_event receive_event=NULL;
		if(!create_event(&receive_event,"create an Ip4 receive event"))return false;
		efi_ip4_completion_token receive_token={.event=receive_event,};
		if(ip4->receive(ip4,&receive_token)!=EFI_SUCCESS){
			close_event(receive_event);
			return require(false,"Ip4 accepts a receive token");
		}
		if(!wait_event(receive_event,"Ip4 receive completion")){
			close_event(receive_event);
			return false;
		}
		close_event(receive_event);
		efi_ip4_receive_data*received=receive_token.packet.rx_data;
		if(receive_token.status==EFI_SUCCESS&&received&&received->fragment_count&&
			received->data_length>=sizeof(marker)){
			uint8_t*payload=received->fragment_table[0].fragment_buffer;
			received_echo_reply=payload[0]==0&&payload[1]==0&&
				!memcmp(payload+8,marker,sizeof(marker));
		}
	}
	if(!require(received_echo_reply,"Ip4 receives the ICMP echo reply"))return false;
	if(!require(ip4->configure(ip4,NULL)==EFI_SUCCESS,
		"Ip4 Configure(NULL) resets the instance"))return false;
	if(!require(ip4->configure(ip4,&config)==EFI_SUCCESS,
		"Ip4 reconfigures after Configure(NULL)"))return false;
	if(!require(ip4->configure(ip4,&config)==EFI_ALREADY_STARTED,
		"Ip4 rejects reconfiguration of a configured instance"))return false;
	if(!require(ip4->configure(ip4,NULL)==EFI_SUCCESS,
		"Ip4 Configure(NULL) clears the test instance"))return false;
	return destroy_child(nic->ip4_binding,handle,"destroy the Ip4 child");
}

static bool test_arp(net_interface*nic){
	efi_guid protocol_guid=EFI_ARP_PROTOCOL_GUID;
	efi_handle handle=0;
	efi_arp_protocol*arp=NULL;
	if(!create_child(nic->arp_binding,&protocol_guid,&handle,(void**)&arp,
		"create an Arp child"))return false;
	uint8_t station[4]={10,0,2,15};
	efi_arp_config_data config={
		.sw_address_type=0x0800,
		.sw_address_length=4,
		.station_address=station,
		.entry_timeout=1000,
		.retry_count=3,
		.retry_timeout=1000,
	};
	if(!require(arp->configure(arp,&config)==EFI_SUCCESS,"Arp configures IPv4 over Ethernet"))return false;
	uint8_t software[4]={10,0,2,200},hardware[6]={0x02,0,0,0,0,0xc8};
	if(!require(arp->add(arp,0,software,hardware,0,0)==EFI_SUCCESS,
		"Arp adds a static mapping"))return false;
	uint32_t entry_length=0,entry_count=0;
	efi_arp_find_data*entries=NULL;
	if(!require(arp->find(arp,1,software,&entry_length,&entry_count,&entries,0)==EFI_SUCCESS&&
		entries&&entry_length>=sizeof(*entries)+10&&entry_count==1,
		"Arp finds the static mapping by software address")){
		if(entries)bs->free_pool(entries);
		return false;
	}
	efi_arp_find_data*found=entries;
	uint8_t*found_fields=(uint8_t*)entries+sizeof(*found);
	bool valid=found->size==entry_length&&found->static_flag&&found->sw_address_length==4&&
		found->hw_address_length==6&&!memcmp(found_fields+4,hardware,6);
	if(!require(bs->free_pool(entries)==EFI_SUCCESS&&valid,"Arp entry exposes its software and hardware addresses"))
		return false;
	if(!require(arp->delete(arp,1,software)==EFI_SUCCESS,"Arp deletes the static mapping"))return false;
	entries=NULL;
	if(!require(arp->find(arp,1,software,&entry_length,&entry_count,&entries,0)==EFI_NOT_FOUND,
		"deleted Arp mapping is no longer found"))return false;
	uint8_t target[4]={10,0,2,2},resolved[6]={0};
	efi_event resolve_event=NULL;
	if(!create_event(&resolve_event,"create an Arp resolution event"))return false;
	efi_status status=arp->request(arp,target,resolve_event,resolved);
	if(status==EFI_NOT_READY){
		if(!wait_event(resolve_event,"Arp resolution completion")){
			close_event(resolve_event);
			return false;
		}
	}else if(status!=EFI_SUCCESS){
		close_event(resolve_event);
		return require(false,"Arp starts address resolution");
	}
	close_event(resolve_event);
	valid=resolved[0]&&!(resolved[0]&1);
	if(!require(valid,"Arp resolves the active host gateway"))return false;
	entries=NULL;
	if(!require(arp->find(arp,1,target,&entry_length,&entry_count,&entries,0)==EFI_SUCCESS&&
		entries&&entry_count==1,"resolved Arp entry is visible")){
		if(entries)bs->free_pool(entries);
		return false;
	}
	uint8_t*resolved_fields=(uint8_t*)entries+sizeof(efi_arp_find_data)+4;
	valid=!memcmp(resolved_fields,resolved,6);
	if(!require(bs->free_pool(entries)==EFI_SUCCESS&&valid,"Arp request and lookup return the same hardware address"))
		return false;
	return destroy_child(nic->arp_binding,handle,"destroy the Arp child");
}

static bool path_vlan_id(efi_handle handle,uint16_t vlan_id){
	efi_guid guid=EFI_DEVICE_PATH_PROTOCOL_GUID;
	efi_device_path_protocol*path=NULL;
	if(bs->handle_proto(handle,&guid,(void**)&path)!=EFI_SUCCESS||!path)return false;
	for(unsigned node=0;node<32;node++){
		if(path->type==DEVICE_PATH_TYPE_END)return false;
		if(path->type==MESSAGING_DEVICE_PATH&&path->sub_type==MSG_VLAN_DP&&
			path->length==sizeof(vlan_device_path)&&
			((vlan_device_path*)path)->vlan_id==vlan_id)return true;
		if(path->length<sizeof(*path))return false;
		path=(void*)((uint8_t*)path+path->length);
	}
	return false;
}

static efi_handle find_vlan_handle(uint16_t vlan_id){
	efi_guid guid=EFI_SIMPLE_NETWORK_PROTOCOL_GUID;
	efi_handle*handles=NULL;
	uintn_t count=0;
	if(bs->locate_handle_buffer(search_by_protocol,&guid,NULL,&count,&handles)!=EFI_SUCCESS)
		return NULL;
	efi_handle found=NULL;
	for(uintn_t i=0;i<count&&!found;i++)if(path_vlan_id(handles[i],vlan_id))found=handles[i];
	bs->free_pool(handles);
	return found;
}

static bool test_vlan(net_interface*nic){
	if(!require(nic->vlan->set(nic->vlan,7,3)==EFI_SUCCESS,"VlanConfig creates a VLAN child"))return false;
	efi_handle vlan_handle=NULL;
	for(unsigned attempt=0;attempt<NET_POLL_MS/10&&!vlan_handle;attempt++){
		vlan_handle=find_vlan_handle(7);
		if(!vlan_handle)bs->stall(10000);
	}
	if(!require(vlan_handle!=NULL&&vlan_handle!=nic->handle,
		"VLAN child appears as a new Simple Network Protocol handle"))return false;
	efi_guid snp_guid=EFI_SIMPLE_NETWORK_PROTOCOL_GUID;
	efi_simple_network_protocol*vlan_snp=NULL;
	if(!require(bs->handle_proto(vlan_handle,&snp_guid,(void**)&vlan_snp)==EFI_SUCCESS&&
		vlan_snp->mode&&vlan_snp->mode->max_packet_size<nic->snp->mode->max_packet_size,
		"VLAN child exposes a Simple Network Protocol with the tagged MTU"))return false;
	uint16_t requested=7,count=0;
	efi_vlan_find_data*entries=NULL;
	if(!require(nic->vlan->find(nic->vlan,&requested,&count,&entries)==EFI_SUCCESS&&
		entries&&count==1,"VlanConfig finds the configured VLAN")){
		if(entries)bs->free_pool(entries);
		return false;
	}
	bool valid=entries[0].vlan_id==7&&entries[0].priority==3;
	if(!require(bs->free_pool(entries)==EFI_SUCCESS&&valid,"VlanConfig preserves ID and priority"))return false;
	if(!require(nic->vlan->remove(nic->vlan,7)==EFI_SUCCESS,"VlanConfig removes the VLAN child"))return false;
	bool gone=false;
	for(unsigned attempt=0;attempt<NET_POLL_MS/10&&!gone;attempt++){
		gone=!find_vlan_handle(7);
		if(!gone)bs->stall(10000);
	}
	if(!require(gone,"removed VLAN child disappears"))return false;
	entries=NULL;
	count=0;
	if(!require(nic->vlan->find(nic->vlan,&requested,&count,&entries)==EFI_NOT_FOUND,
		"removed VLAN is no longer reported"))return false;
	return true;
}

static bool read_ports(efi_handle image){
	efi_guid guid=EFI_LOADED_IMAGE_PROTOCOL_GUID;
	efi_loaded_image_protocol*loaded=NULL;
	if(!bs||bs->handle_proto(image,&guid,(void**)&loaded)!=EFI_SUCCESS||!loaded||
		!loaded->load_options||!loaded->load_options_size)return false;
	const char16*text=loaded->load_options;
	size_t units=loaded->load_options_size/sizeof(char16);
	unsigned values[2];
	for(size_t value=0;value<2;value++){
		size_t at=0;
		while(at<units&&(text[at]==' '||text[at]=='\t'))at++;
		if(at>=units||text[at]<'0'||text[at]>'9')return false;
		unsigned number=0;
		while(at<units&&text[at]>='0'&&text[at]<='9'){
			number=number*10+(unsigned)(text[at]-'0');
			if(number>65535)return false;
			at++;
		}
		values[value]=number;
		text+=at;
		units-=at;
	}
	if(!values[0]||!values[1])return false;
	while(units&&(*text==' '||*text=='\t')){text++;units--;}
	restricted=units&&*text=='r';
	NET_UDP_PORT=(uint16_t)values[0];
	NET_TCP_PORT=(uint16_t)values[1];
	return true;
}

efi_status efi_entry(efi_handle image,efi_system_table*system){
	if(!system||!system->boot_services||!system->con_stdout)return EFI_LOAD_ERROR;
	bs=system->boot_services;
	system_table=system;
	say("EFI network protocol probe starting");
	if(!require(read_ports(image),"read the echo server ports from the command line"))
		return EFI_DEVICE_ERROR;
	if(restricted)bs->stall(1000000);
	net_interface nic={0};
	if(!locate_interface(&nic))return EFI_DEVICE_ERROR;
	if(!test_ip6_config(&nic))return EFI_DEVICE_ERROR;
	if(!check_device_path(&nic))return EFI_DEVICE_ERROR;
	if(!restricted&&!check_adapter(&nic))return EFI_DEVICE_ERROR;
	if(restricted){
		uint32_t policy=efi_ip4_config2_policy_static;
		if(!require(nic.snp->start(nic.snp)==EFI_ACCESS_DENIED&&
			nic.snp->initialize(nic.snp,0,0)==EFI_ACCESS_DENIED,
			"unprivileged callers cannot start or initialize a raw interface"))return EFI_DEVICE_ERROR;
		if(!require(nic.config->set_data(nic.config,efi_ip4_config2_data_type_policy,
			sizeof(policy),&policy)==EFI_ACCESS_DENIED,
			"unprivileged callers cannot configure IPv4"))return EFI_DEVICE_ERROR;
		if(!require(nic.vlan->set(nic.vlan,9,1)==EFI_ACCESS_DENIED,
			"unprivileged callers cannot configure VLANs"))return EFI_DEVICE_ERROR;
		efi_guid udp_guid=EFI_UDP4_PROTOCOL_GUID;
		efi_handle udp_handle=0;
		efi_udp4_protocol*udp=NULL;
		if(!create_child(nic.udp4_binding,&udp_guid,&udp_handle,(void**)&udp,
			"create an unprivileged Udp4 child"))return EFI_DEVICE_ERROR;
		efi_udp4_config_data udp_config={
			.use_default_address=1,
			.station_port=0,
			.remote_address={.Addr={10,0,2,2}},
			.remote_port=NET_UDP_PORT,
		};
		efi_udp4_config_data low_udp_config=udp_config;
		low_udp_config.station_port=53;
		if(!require(udp->configure(udp,&low_udp_config)==EFI_ACCESS_DENIED,
			"unprivileged Udp4 rejects a privileged low port"))return EFI_DEVICE_ERROR;
		if(!require(udp->configure(udp,&udp_config)==EFI_SUCCESS&&
			udp->configure(udp,NULL)==EFI_SUCCESS,
			"unprivileged callers can configure and reset Udp4"))return EFI_DEVICE_ERROR;
		if(!destroy_child(nic.udp4_binding,udp_handle,"destroy the unprivileged Udp4 child"))
			return EFI_DEVICE_ERROR;
		efi_guid tcp_guid=EFI_TCP4_PROTOCOL_GUID;
		efi_handle tcp_handle=0;
		efi_tcp4_protocol*tcp=NULL;
		if(!create_child(nic.tcp4_binding,&tcp_guid,&tcp_handle,(void**)&tcp,
			"create an unprivileged Tcp4 child"))return EFI_DEVICE_ERROR;
		efi_tcp4_config_data tcp_config={
			.time_to_live=64,
			.access_point={
				.use_default_address=1,
				.remote_address={.Addr={10,0,2,2}},
				.remote_port=NET_TCP_PORT,
				.active_flag=1,
			},
		};
		efi_tcp4_config_data low_tcp_config=tcp_config;
		low_tcp_config.access_point.station_port=80;
		if(!require(tcp->configure(tcp,&low_tcp_config)==EFI_ACCESS_DENIED,
			"unprivileged Tcp4 rejects a privileged low port"))return EFI_DEVICE_ERROR;
		if(!require(tcp->configure(tcp,&tcp_config)==EFI_SUCCESS&&
			tcp->configure(tcp,NULL)==EFI_SUCCESS,
			"unprivileged callers can configure and reset Tcp4"))return EFI_DEVICE_ERROR;
		if(!destroy_child(nic.tcp4_binding,tcp_handle,"destroy the unprivileged Tcp4 child"))
			return EFI_DEVICE_ERROR;
		if(!require(nic.snp->stop(nic.snp)==EFI_ACCESS_DENIED,
			"unprivileged callers cannot stop the interface"))return EFI_DEVICE_ERROR;
		say("EFI network unprivileged probe passed");
		return EFI_SUCCESS;
	}
	if(!snp_start(&nic))return EFI_DEVICE_ERROR;
	if (!test_dhcp4(&nic))
		return EFI_DEVICE_ERROR;
	if (!test_dhcp4_renew(&nic))
		return EFI_DEVICE_ERROR;
	if(!configure_ipv4(&nic))return EFI_DEVICE_ERROR;
	if (!test_mnp(&nic))
		return EFI_DEVICE_ERROR;
	if (!test_dns4(&nic))
		return EFI_DEVICE_ERROR;
	efi_handle low_udp_handle=0,low_tcp_handle=0;
	efi_udp4_protocol*low_udp=NULL;
	efi_tcp4_protocol*low_tcp=NULL;
	efi_guid low_udp_guid=EFI_UDP4_PROTOCOL_GUID;
	if(!create_child(nic.udp4_binding,&low_udp_guid,
		&low_udp_handle,(void**)&low_udp,"create a privileged low-port Udp4 child"))
		return EFI_DEVICE_ERROR;
	efi_udp4_config_data low_udp_config={
		.station_port=53,
		.remote_address={.Addr={10,0,2,2}},
		.remote_port=NET_UDP_PORT,
	};
	if(!require(low_udp->configure(low_udp,&low_udp_config)==EFI_SUCCESS&&
		low_udp->configure(low_udp,NULL)==EFI_SUCCESS,
		"privileged Udp4 binds a low port"))return EFI_DEVICE_ERROR;
	if(!destroy_child(nic.udp4_binding,low_udp_handle,"destroy the privileged low-port Udp4 child"))
		return EFI_DEVICE_ERROR;
	efi_guid low_tcp_guid=EFI_TCP4_PROTOCOL_GUID;
	if(!create_child(nic.tcp4_binding,&low_tcp_guid,
		&low_tcp_handle,(void**)&low_tcp,"create a privileged low-port Tcp4 child"))
		return EFI_DEVICE_ERROR;
	efi_tcp4_config_data low_tcp_config={
		.access_point={
			.station_port=80,
			.remote_address={.Addr={10,0,2,2}},
			.remote_port=NET_TCP_PORT,
		},
	};
	if(!require(low_tcp->configure(low_tcp,&low_tcp_config)==EFI_SUCCESS&&
		low_tcp->configure(low_tcp,NULL)==EFI_SUCCESS,
		"privileged Tcp4 binds a low port"))return EFI_DEVICE_ERROR;
	if(!destroy_child(nic.tcp4_binding,low_tcp_handle,"destroy the privileged low-port Tcp4 child"))
		return EFI_DEVICE_ERROR;
	if(!test_udp4(&nic))return EFI_DEVICE_ERROR;
	if(!test_tcp4(&nic))return EFI_DEVICE_ERROR;
	if(!test_ip4(&nic))return EFI_DEVICE_ERROR;
	if(!test_arp(&nic))return EFI_DEVICE_ERROR;
	if(!test_vlan(&nic))return EFI_DEVICE_ERROR;
	efi_handle stop_handle=0;
	efi_udp4_protocol*stop_udp=NULL;
	efi_guid stop_guid=EFI_UDP4_PROTOCOL_GUID;
	if(!create_child(nic.udp4_binding,&stop_guid,
		&stop_handle,(void**)&stop_udp,"create a SNP Stop pending-operation child"))
		return EFI_DEVICE_ERROR;
	efi_udp4_config_data stop_config={
		.station_port=0,
		.remote_address={.Addr={10,0,2,2}},
		.remote_port=NET_UDP_PORT,
	};
	if(!require(stop_udp->configure(stop_udp,&stop_config)==EFI_SUCCESS,
		"configure the SNP Stop pending-operation child"))return EFI_DEVICE_ERROR;
	efi_event stop_event=NULL;
	if(!create_event(&stop_event,"create a SNP Stop pending event"))return EFI_DEVICE_ERROR;
	efi_udp4_completion_token stop_token={.event=stop_event,};
	if(!require(stop_udp->receive(stop_udp,&stop_token)==EFI_SUCCESS,
		"queue a receive before SNP Stop"))return EFI_DEVICE_ERROR;
	if(!require(nic.snp->stop(nic.snp)==EFI_SUCCESS,
		"SNP Stop accepts an owned child with a pending operation"))return EFI_DEVICE_ERROR;
	bool stop_aborted=wait_event(stop_event,"SNP Stop pending-event completion");
	close_event(stop_event);
	if(!require(stop_aborted&&stop_token.status==EFI_ABORTED,
		"SNP Stop aborts pending operations with EFI_ABORTED"))return EFI_DEVICE_ERROR;
	if(!require(stop_udp->configure(stop_udp,NULL)==EFI_SUCCESS,
		"reset the SNP Stop test child"))return EFI_DEVICE_ERROR;
	if(!destroy_child(nic.udp4_binding,stop_handle,"destroy the SNP Stop test child"))
		return EFI_DEVICE_ERROR;
	if(!require(nic.snp->start(nic.snp)==EFI_SUCCESS&&
		nic.snp->initialize(nic.snp,0,0)==EFI_SUCCESS,
		"SNP restarts after the pending-operation Stop test"))return EFI_DEVICE_ERROR;
	efi_handle remove_handle=0;
	efi_udp4_protocol*remove_udp=NULL;
	efi_guid remove_guid=EFI_UDP4_PROTOCOL_GUID;
	if(!create_child(nic.udp4_binding,&remove_guid,
		&remove_handle,(void**)&remove_udp,"create a cancellation child"))
		return EFI_DEVICE_ERROR;
	efi_udp4_config_data remove_config={
		.station_port=0,
		.remote_address={.Addr={10,0,2,2}},
		.remote_port=NET_UDP_PORT,
	};
	if(!require(remove_udp->configure(remove_udp,&remove_config)==EFI_SUCCESS,
		"configure the cancellation child"))return EFI_DEVICE_ERROR;
	efi_event removal_event=NULL;
	if(!create_event(&removal_event,"create a cancellation pending event"))return EFI_DEVICE_ERROR;
	efi_udp4_completion_token removal_token={.event=removal_event,};
	if(!require(remove_udp->receive(remove_udp,&removal_token)==EFI_SUCCESS,
		"queue an operation before cancellation"))return EFI_DEVICE_ERROR;
	if(!require(remove_udp->cancel(remove_udp,NULL)==EFI_SUCCESS,
		"cancel the pending operation"))return EFI_DEVICE_ERROR;
	close_event(removal_event);
	if(!require(remove_udp->configure(remove_udp,NULL)==EFI_SUCCESS,
		"reset the cancellation test child"))return EFI_DEVICE_ERROR;
	if(!destroy_child(nic.udp4_binding,remove_handle,"destroy the cancellation test child"))
		return EFI_DEVICE_ERROR;
	say("EFI network probe passed");
	return EFI_SUCCESS;
}
