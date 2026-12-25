/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "efi-net-regression"
#include"../../uefi/providers/network/network-private.h"
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include <kernel/time/timer.h>
#include<netinet/in.h>
#include<netinet/ip.h>

typedef struct net_fixture{
	efi_domain*domain;
	efi_net_state state;
	efi_net_nic nic;
	efi_net_child*child;
	net_device*dev;
	uintn_t memory,event;
	unsigned sent;
	int xmit_error;
	unsigned route_target;
	bool route_changed;
	uint8_t*route_buffer;
	size_t route_capacity;
}net_fixture;

static net_fixture*fixture_new(efi_net_child_kind kind);
static void fixture_free(net_fixture*f);

static unsigned passed,failed;
static unsigned packet_allocs,packet_frees;

static bool check(bool ok,const char*what){
	if(ok)passed++;
	else failed++,log_error("FAIL: %s",what);
	return ok;
}

typedef struct request_publish_race{
	net_fixture*fixture;
	socket*sock;
	bool unpublished;
	bool uninitialized;
}request_publish_race;

typedef struct dhcp_sync_race{
	net_fixture *fixture;
	unsigned receives;
	unsigned sends;
	bool reply;
	bool timeout;
	bool no_server;
	bool lock_released;
}dhcp_sync_race;

typedef struct dhcp_frame_socket{
	uint8_t frame[EFI_NET_FRAME_MAX];
	size_t length;
	unsigned junk_remaining,received,sent;
	bool delivered;
}dhcp_frame_socket;

#ifdef CONFIG_SELFTEST
static void*test_packet_alloc(size_t size){void*p=malloc(size);if(p)packet_allocs++;return p;}
static void test_packet_free(void*p){if(p)packet_frees++;free(p);}
static void test_dhcp4_body_read_leak(void){
	net_fixture*f=fixture_new(EFI_NET_CHILD_DHCP4);
	efi_dhcp4_packet*request;
	efi_dhcp4_transmit_receive_token*token;
	efi_dhcp4_packet copied_header;
	mm_struct*mm;
	uintn_t pool=0,packet_address,body_address;
	uint8_t body[256];
	bool body_protected=false;
	if(!check(f!=NULL,"construct DHCP4 body-read failure fixture"))return;
	mm=efi_domain_mm_get(f->domain);
	if(!check(mm!=NULL,"get DHCP4 body-read domain mapping"))goto done;
	if(!check(efi_domain_allocate_pool(f->domain,efi_bs_data,2*PAGE_SIZE,&pool)==EFI_SUCCESS,
		  "allocate a two-page DHCP4 packet fixture"))goto done;
	packet_address=pool+PAGE_SIZE-sizeof(*request);
	body_address=packet_address+sizeof(*request);
	if(!check(mm_protect_pinned(mm,body_address,PAGE_SIZE,0)==0,
		  "make the DHCP4 packet body page unreadable"))goto done;
	body_protected=true;
	request=(void*)mm_phys_to_virt(packet_address);
	memset(request,0,sizeof(*request));
	request->size=sizeof(*request)+sizeof(body);
	request->length=sizeof(body);
	check(mm_copy_from_user(mm,&copied_header,packet_address,sizeof(copied_header))==0 &&
	      copied_header.size==request->size&&copied_header.length==request->length,
	      "the body-boundary packet header is readable and valid");
	check(mm_copy_from_user(mm,body,body_address,sizeof(body))!=0,
	      "the DHCP4 packet body page cannot be read");
	token=(void*)mm_phys_to_virt(f->memory+2300);
	memset(token,0,sizeof(*token));token->remote_address=(efi_ipv4_address){.Addr={255,255,255,255}};
	token->timeout_value=1;token->packet=(void*)packet_address;
	list_obj_add(&f->state.nics,&f->nic.node);
	uint64_t tx_args[]={f->child->backing,f->memory+2300};
	packet_allocs=packet_frees=0;
	efi_net_test_set_dhcp4_packet_hook(test_packet_alloc,test_packet_free);
	check(efi_net_protocol(f->domain,f->child,EFI_NET_DHCP4_TRANSMIT_RECEIVE,tx_args)==EFI_INVALID_PARAMETER,
	      "body read failure is rejected");
	efi_net_test_set_dhcp4_packet_hook(NULL,NULL);
	check(packet_allocs==1&&packet_frees==packet_allocs,
	      "body read failure releases its allocated packet");
	list_obj_strip(&f->state.nics,&f->nic.node);
done:
	if(body_protected)
		check(mm_protect_pinned(mm,body_address,PAGE_SIZE,VM_READ|VM_WRITE)==0,
		      "restore the DHCP4 packet body page");
	if(pool)
		check(efi_domain_free_pool(f->domain,pool)==EFI_SUCCESS,
		      "release the DHCP4 packet fixture");
	fixture_free(f);
}
#endif

static int dhcp_sync_sendmsg(socket*sock,socket_message*message,size_t*sent){
	dhcp_sync_race*race=sock->private;
	race->sends++;
	*sent=message->length;
	return 0;
}

static int dhcp_sync_recvmsg(socket*sock,socket_message*message,size_t*received){
	dhcp_sync_race*race=sock->private;
	race->receives++;
	if (race->reply && race->receives == 1) {
		efi_net_child *child = race->fixture->child;
		uint8_t packet[256] = { 0 };
		packet[0] = 2;
		packet[1] = 1;
		packet[2] = 6;
		packet[4] = (uint8_t)(child->dhcp4_xid >> 24);
		packet[5] = (uint8_t)(child->dhcp4_xid >> 16);
		packet[6] = (uint8_t)(child->dhcp4_xid >> 8);
		packet[7] = (uint8_t)child->dhcp4_xid;
		memcpy(packet + 16, (uint8_t[]){ 10, 0, 2, 15 }, 4);
		memcpy(packet + 28, child->nic->mac, 6);
		memcpy(packet + 236, (uint8_t[]){ 99, 130, 83, 99 }, 4);
		packet[240] = 53;
		packet[241] = 1;
		packet[242] = 5;
		packet[243] = 1;
		packet[244] = 4;
		memcpy(packet + 245, (uint8_t[]){ 255, 255, 255, 0 }, 4);
		packet[249] = 54;
		packet[250] = 4;
		memcpy(packet + 251, (uint8_t[]){ 10, 0, 2, 2 }, 4);
		packet[255] = 255;
		memcpy((void *)message->iov[0].base, packet, sizeof(packet));
		*received = sizeof(packet);
		return 0;
	}
	*received=0;
	return EAGAIN;
}

static int dhcp_frame_sendmsg(socket*sock,socket_message*message,size_t*sent){
	dhcp_frame_socket*state=sock->private;
	state->sent++;
	*sent=message->length;
	return 0;
}

static int dhcp_frame_recvmsg(socket*sock,socket_message*message,size_t*received){
	dhcp_frame_socket*state=sock->private;
	state->received++;
	if(state->junk_remaining){
		uint8_t junk[14]={0};
		state->junk_remaining--;
		memcpy((void*)message->iov[0].base,junk,sizeof(junk));
		*received=sizeof(junk);
		return 0;
	}
	if(state->delivered){
		*received=0;
		return EAGAIN;
	}
	memcpy((void*)message->iov[0].base,state->frame,state->length);
	*received=state->length;
	state->delivered=true;
	return 0;
}

static bool dhcp_frame_socket_init(
	dhcp_frame_socket*state,efi_net_child*child,uint32_t lease_seconds
){
	uint8_t packet[300]={0};
	uint8_t server_mac[ETH_ALEN]={0x52,0x55,0,0,2,2};
	uint8_t server_ip[4]={10,0,2,2};
	uint8_t client_ip[4]={10,0,2,15};
	size_t offset=240;
	packet[0]=2,packet[1]=1,packet[2]=6;
	packet[4]=(uint8_t)(child->dhcp4_xid>>24);
	packet[5]=(uint8_t)(child->dhcp4_xid>>16);
	packet[6]=(uint8_t)(child->dhcp4_xid>>8);
	packet[7]=(uint8_t)child->dhcp4_xid;
	memcpy(packet+16,client_ip,sizeof(client_ip));
	memcpy(packet+28,child->nic->mac,ETH_ALEN);
	memcpy(packet+236,(uint8_t[]){99,130,83,99},4);
	packet[offset++]=53,packet[offset++]=1,packet[offset++]=5;
	packet[offset++]=54,packet[offset++]=4;
	memcpy(packet+offset,server_ip,sizeof(server_ip)),offset+=sizeof(server_ip);
	packet[offset++]=51,packet[offset++]=4;
	packet[offset++]=(uint8_t)(lease_seconds>>24);
	packet[offset++]=(uint8_t)(lease_seconds>>16);
	packet[offset++]=(uint8_t)(lease_seconds>>8);
	packet[offset++]=(uint8_t)lease_seconds;
	packet[offset++]=1,packet[offset++]=4;
	memcpy(packet+offset,(uint8_t[]){255,255,255,0},4),offset+=4;
	packet[offset++]=255;
	return efi_net_dhcp_frame_build(state->frame,sizeof(state->frame),
		server_mac,child->nic->mac,server_ip,client_ip,67,68,packet,offset,
		&state->length);
}

static const socket_operations dhcp_frame_socket_ops={
	.sendmsg=dhcp_frame_sendmsg,
	.recvmsg=dhcp_frame_recvmsg,
};

static void dhcp_sync_wait_hook(efi_net_child *child)
{
	dhcp_sync_race *race = child->test_dhcp4_socket->private;
	if (race->reply)
		child->dhcp4_tx_deadline = timer_read_milliseconds() - 1;
	else if (race->timeout)
		child->dhcp4_tx_deadline = 0;
	else if (race->no_server) {
		/* Let the real token deadline expire without a DHCP response. */
	}
	else {
		child->dhcp4_state = 4;
		child->dhcp4_result = EFI_SUCCESS;
		child->dhcp4_reply_length = 1;
		child->dhcp4_reply_packet[0] = 1;
	}
	if (!mutex_trylock(&child->nic->state->lock)) {
		race->lock_released = true;
		mutex_unlock(&child->nic->state->lock);
	}
}

static void request_publish_race_hook(efi_net_request*request){
	request_publish_race*race=efi_net_request_begin_hook_data;
	if(!race)return;
	race->uninitialized=!request->scratch;
	race->unpublished=!request->published;
}

static int request_race_recvmsg(socket*sock,socket_message*message,size_t*received){
	(void)sock;(void)message;*received=0;
	return EAGAIN;
}

static void test_request_publish_race(void){
	static const socket_operations ops={.recvmsg=request_race_recvmsg};
	net_fixture*f=fixture_new(EFI_NET_CHILD_DNS4);
	if(!check(f!=NULL,"construct DNS request publication fixture"))return;
	socket sock={.ops=&ops};
	request_publish_race race={.fixture=f,.sock=&sock};
	list_obj_add(&f->state.nics,&f->nic.node);
	efi_net_test_set_request_begin_hook(request_publish_race_hook,&race);
	uintn_t token=f->memory+3072;
	efi_net_request*request=NULL;
	efi_status status=efi_net_request_begin(f->domain,&f->child->rx_queue,
		EFI_NET_REQUEST_RECEIVE,token,0,0,0,&request);
	efi_net_test_set_request_begin_hook(NULL,NULL);
	check(status==EFI_SUCCESS&&request,"allocate DNS request after hook");
	check(race.uninitialized&&race.unpublished,
	      "request is initialized before queue publication");
	check(!efi_net_request_pending(&f->child->rx_queue),
	      "worker cannot observe request before publication");
	if(request){
		request->scratch=malloc(1);
		efi_net_request_publish(request);
		check(request->published,"initialized request publishes exactly once");
		efi_net_request_complete(f->domain,request,EFI_SUCCESS);
	}
	list_obj_strip(&f->state.nics,&f->nic.node);
	fixture_free(f);
}

static void test_dhcp_sync_protocol(void){
	static const socket_operations ops={.sendmsg=dhcp_sync_sendmsg,
					    .recvmsg=dhcp_sync_recvmsg};
	net_fixture*f=fixture_new(EFI_NET_CHILD_DHCP4);
	if(!check(f!=NULL,"construct synchronous DHCP protocol fixture"))return;
	dhcp_sync_race race={.fixture=f,.lock_released=false};
	socket sock={.ops=&ops,.private=&race};
	list_obj_add(&f->state.nics,&f->nic.node);
	memcpy(f->nic.mac,
	       (uint8_t[]){ 0x52, 0x54, 0x00, 0x12, 0x34, 0x56 }, ETH_ALEN);
	f->child->test_dhcp4_socket=&sock;
	efi_status status;
	f->child->dhcp4_state = 1;
	f->child->configured = true;
	efi_dhcp4_config_data*config=(void*)mm_phys_to_virt(f->memory+2800);
	memzero(config,sizeof(*config));
	f->child->dhcp4_state=2;
	f->child->sock=&sock;
	f->child->dhcp4_sync=true;
	uint64_t configure_args[]={f->child->backing,f->memory+2800};
	mutex_lock_uninterruptible(&f->state.lock);
	status=efi_net_protocol(
		f->domain,f->child,EFI_NET_DHCP4_CONFIGURE,configure_args);
	mutex_unlock(&f->state.lock);
	check(status==EFI_ACCESS_DENIED&&f->child->dhcp4_state==2&&
		f->child->sock==&sock,
		"synchronous Start rejects reentrant Configure without replacing its socket");
	f->child->dhcp4_sync=false;
	f->child->sock=NULL;
	f->child->dhcp4_state=1;
	efi_net_test_set_dhcp4_sync_wait_hook(dhcp_sync_wait_hook);
	uint64_t start_args[]={f->child->backing,0};
	mutex_lock_uninterruptible(&f->state.lock);
	status=efi_net_protocol(
		f->domain, f->child, EFI_NET_DHCP4_START, start_args);
	mutex_unlock(&f->state.lock);
	log_info("sync Start status=%lx sends=%u lock=%u",
		 (unsigned long)status, race.sends, race.lock_released);
	check(status==EFI_SUCCESS&&race.sends==1&&race.lock_released,
	      "Start(NULL) sends and waits without holding the network lock");
	race.lock_released=false;
	efi_dhcp4_mode_data*mode=(void*)mm_phys_to_virt(f->memory+2500);
	memset(mode,0,sizeof(*mode));
	uint64_t mode_args[]={f->child->backing,f->memory+2500};
	check(efi_net_protocol(f->domain, f->child, EFI_NET_DHCP4_GET_MODE_DATA,
			       mode_args) == EFI_SUCCESS && mode->state == 4,
	      "GetModeData reports the synchronous Start state");
	if(mode->reply_packet)(void)efi_domain_free_pool(f->domain,
		(uintn_t)mode->reply_packet);
	f->child->test_dhcp4_socket = NULL;
	f->child->sock = NULL;
	f->child->dhcp4_event = NULL;
	f->child->dhcp4_tx_token = 0;
	f->child->test_dhcp4_socket=&sock;
	efi_dhcp4_packet*request=(void*)mm_phys_to_virt(f->memory+3000);
	memset(request,0,300);
	request->size=8+256;
	request->length=256;
	request->packet[0]=1;
	request->packet[1]=1;
	request->packet[2]=6;
	request->packet[4]=0x12;
	request->packet[7]=0x34;
	memcpy(request->packet+28,f->nic.mac,6);
	memcpy(request->packet+236,(uint8_t[]){99,130,83,99},4);
	request->packet[240]=53;
	request->packet[241]=1;
	request->packet[242]=1;
	request->packet[243]=255;
	efi_dhcp4_transmit_receive_token*token=
		(void*)mm_phys_to_virt(f->memory+2300);
	memset(token,0,sizeof(*token));
	token->remote_address=(efi_ipv4_address){.Addr={255,255,255,255}};
	token->timeout_value=1;
	token->packet=(void *)(f->memory+3000);
	uint64_t tx_args[]={f->child->backing,f->memory+2300};
	race.receives=0;
	race.sends=0;
	race.lock_released=false;
	race.reply=false;
	race.timeout=true;
	mutex_lock_uninterruptible(&f->state.lock);
	status=efi_net_protocol(
		f->domain, f->child, EFI_NET_DHCP4_TRANSMIT_RECEIVE, tx_args);
	mutex_unlock(&f->state.lock);
	log_info("sync tx status=%lx token=%lx sends=%u receives=%u lock=%u state=%u event=%lx tx=%lx sock=%p",
		 (unsigned long)status, (unsigned long)token->status, race.sends,
		 race.receives, race.lock_released, f->child->dhcp4_state,
		 (unsigned long)f->child->dhcp4_event,
		 (unsigned long)f->child->dhcp4_tx_token, f->child->sock);
	check(status==EFI_TIMEOUT&&token->status==EFI_TIMEOUT&&race.sends==1,
	      "TransmitReceive(NULL) reaches its timeout deadline");
	race.receives=0;
	race.sends=0;
	race.lock_released=false;
	race.timeout=false;
	race.no_server=true;
	uint64_t no_server_start=timer_read_milliseconds();
	mutex_lock_uninterruptible(&f->state.lock);
	status=efi_net_protocol(
		f->domain,f->child,EFI_NET_DHCP4_TRANSMIT_RECEIVE,tx_args);
	mutex_unlock(&f->state.lock);
	uint64_t no_server_elapsed=timer_read_milliseconds()-no_server_start;
	check(status==EFI_TIMEOUT&&token->status==EFI_TIMEOUT&&
		no_server_elapsed>=900&&no_server_elapsed<3000,
		"TransmitReceive without a DHCP server honors its one-second token timeout");
	f->child->test_dhcp4_socket=NULL;
	list_obj_strip(&f->state.nics,&f->nic.node);
	fixture_free(f);
	efi_net_test_set_dhcp4_sync_wait_hook(NULL);
}

static int test_xmit(net_device*dev,const void*data,size_t length){
	(void)data;(void)length;
	net_fixture*f=dev->private;
	f->sent++;
	return f->xmit_error;
}

static void fixture_free(net_fixture*f){
	if(!f)return;
	while(f->nic.children){
		efi_net_child*child=container_of(list_first(f->nic.children),efi_net_child,node);
		child->sock=NULL;
		(void)efi_net_destroy_child(f->domain,&f->nic,child->handle);
	}
	if(f->domain){
		if(f->event)(void)efi_event_close(f->domain,f->event);
		if(f->memory)(void)efi_domain_free_pool(f->domain,f->memory);
		(void)efi_domain_destroy(f->domain);
		efi_domain_unref(f->domain);
	}
	if(f->dev){
		if(f->dev->registered)(void)netdev_unregister(f->dev);
		netdev_put(f->dev);
	}
	free(f);
}

static net_fixture*fixture_new(efi_net_child_kind kind){
	static const net_device_ops ops={.start_xmit=test_xmit};
	net_fixture*f=zalloc(sizeof(*f));
	if(!f)return NULL;
	f->dev=netdev_alloc(0,"efiregr0",&ops);
	if(!f->dev)goto fail;
	f->dev->private=f;
	f->dev->type=ARPHRD_ETHER;
	f->dev->addr_len=ETH_ALEN;
	f->dev->mtu=1500;
	memcpy(f->dev->dev_addr,
	       (uint8_t[]){ 0x52, 0x54, 0x00, 0x12, 0x34, 0x56 }, ETH_ALEN);
	if(netdev_register(f->dev))goto fail;
	if(netdev_set_up(f->dev,true))goto fail;
	f->domain=efi_domain_create(10,EFI_EXECUTION_AUTO);
	if(!f->domain)goto fail;
	f->state.domain=f->domain;
	f->state.owner=task_current();
	f->state.lock=(mutex)mutex_initiator("efi-regression");
	f->state.worker_lock=(spinlock)spinlock_initiator;
	f->state.worker_wait=(wait_queue)wait_queue_initiator("efi-regression-worker");
	f->nic.state=&f->state;
	f->nic.dev=f->dev;
	f->nic.ifindex=f->dev->ifindex;
	f->nic.refs=1;
	if(efi_domain_allocate_pool(f->domain,efi_bs_data,4096,&f->memory))goto fail;
	memset((void*)mm_phys_to_virt(f->memory),0,4096);
	f->nic.handle=f->memory+2048;
	efi_protocol_binding bindings[] = {
		{ gEfiIp4ServiceBindingProtocolGuid, f->memory + 2048 },
		{ gEfiUdp4ServiceBindingProtocolGuid, f->memory + 2064 },
		{ gEfiTcp4ServiceBindingProtocolGuid, f->memory + 2080 },
		{ gEfiArpServiceBindingProtocolGuid, f->memory + 2096 },
		{ gEfiDhcp4ServiceBindingProtocolGuid, f->memory + 2112 },
		{ gEfiManagedNetworkServiceBindingProtocolGuid, f->memory + 2128 },
		{ gEfiDns4ServiceBindingProtocolGuid, f->memory + 2144 },
	};
	if(efi_protocol_install_many(f->domain,&f->nic.handle,bindings,ARRAY_SIZE(bindings),false,true,NULL,NULL))goto fail;
	if(efi_event_create(f->domain,0,0,0,0,&f->event))goto fail;
	if(efi_net_create_child(f->domain,&f->nic,kind,f->memory))goto fail;
	f->child=container_of(list_first(f->nic.children),efi_net_child,node);
	f->child->configured=true;
	return f;
fail:
	fixture_free(f);
	return NULL;
}

static void test_dhcp_frame_fields(void){
	static const uint8_t mac[6]={2,0,0,0,0,1},address[4]={192,0,2,1};
	uint8_t frame[64],*ip=frame+14;
	size_t length=0;
	memset(frame,0xa5,sizeof(frame));
	check(efi_net_dhcp_frame_build(frame,sizeof(frame),mac,mac,address,address,
		68,67,mac,sizeof(mac),&length)&&!ip[1]&&!ip[4]&&!ip[5]&&!ip[7],
		"a DHCP frame sends nothing left over in its buffer");
}

static void test_ip4_layout(void){
	net_fixture*f=fixture_new(EFI_NET_CHILD_IP4);
	if(!check(f!=NULL,"construct IPv4 receive regression fixture"))return;
	uint8_t*packet=malloc(8192);
	if(!check(packet!=NULL,"allocate cross-page IPv4 payload"))goto done;
	for(unsigned trial=0;trial<3;trial++){
		size_t payload=trial==0?0:trial==1?31:5000;
		size_t options=trial==1?0:4;
		size_t header=sizeof(struct iphdr)+options,total=header+payload;
		memset(packet,0x5a,total);
		struct iphdr*ip=(void*)packet;
		ip->version=4;ip->ihl=header/4;ip->tot_len=htons(total);
		efi_status status=efi_net_test_ip4_rx_build(f->domain,f->child,f->memory,packet,total);
		uintn_t pool=0;
		(void)mm_copy_from_user(f->domain->mm,&pool,
			f->memory+offsetof(efi_ip4_completion_token,packet),sizeof(pool));
		if(!check(status==EFI_SUCCESS&&pool,"build IPv4 receive data"))break;
		efi_ip4_receive_data*rx=(void*)mm_phys_to_virt(pool);
		size_t offset=offsetof(efi_ip4_receive_data,fragment_table)+sizeof(efi_ip4_fragment_data);
		bool layout=(uintn_t)rx->header==pool+offset&&
			(uintn_t)rx->fragment_table[0].fragment_buffer==pool+offset+header&&
			(!options||(uintn_t)rx->options==pool+offset+sizeof(efi_ip4_header));
		check(layout,"IPv4 header options and payload occupy consecutive allocated bytes");
		if(layout){
			check(rx->data_length==payload&&rx->options_length==options&&
				!memcmp((uint8_t*)rx+offset,packet,total),
				"IPv4 zero short and cross-page payloads preserve their bytes");
			size_t extent=0;
			check(!efi_domain_pool_extent(f->domain,pool,&extent)&&offset+total<=extent,
				"IPv4 payload end remains inside its allocated pages");
			uintn_t adjacent=pool+extent;
			efi_status reserved=efi_domain_allocate_pages(f->domain,allocate_address,efi_bs_data,1,&adjacent);
			if(check(reserved==EFI_SUCCESS,"reserve an adjacent IPv4 receive canary page")){
				memset((void*)mm_phys_to_virt(adjacent),0xa5,PAGE_SIZE);
				memcpy((uint8_t*)rx+offset,packet,total);
				bool intact=true;
				for(size_t i=0;i<PAGE_SIZE;i++)
					if(((uint8_t*)mm_phys_to_virt(adjacent))[i]!=0xa5)intact=false;
				check(intact,"IPv4 receive copy preserves the adjacent allocation canary");
				(void)efi_domain_free_pages(f->domain,adjacent,1);
			}
		}
		efi_net_rx_clear(f->domain,f->child);
		if(!layout)break;
	}
	free(packet);
done:
	fixture_free(f);
}

static int blocked_send(socket*sock,socket_message*message,size_t*sent){
	(void)sock;(void)message;*sent=0;
	return EAGAIN;
}

static void test_queued_transmit(void){
	static const socket_operations ops={.sendmsg=blocked_send};
	for(unsigned kind=EFI_NET_CHILD_IP4;kind<=EFI_NET_CHILD_TCP4;kind++){
		net_fixture*f=fixture_new(kind);
		if(!check(f!=NULL,"construct queued transmit regression fixture"))return;
		socket sock={.ops=&ops};
		f->child->sock=&sock;
		f->child->remote_address=htonl(0x0a000202);
		f->child->remote_port=7;
		void*first_buffer=NULL;
		for(unsigned n=0;n<2;n++){
			uintn_t token=f->memory+64+n*128,tx=f->memory+512+n*128;
			uintn_t payload=f->memory+1024+n*256;
			size_t length=n?7:200;
			memset((void*)mm_phys_to_virt(payload),n?'b':'a',length);
			uint64_t args[]={f->child->backing,token};
			efi_status status;
			if(kind==EFI_NET_CHILD_IP4){
				efi_ip4_completion_token*t=(void*)mm_phys_to_virt(token);
				*t=(efi_ip4_completion_token){.event=(void*)f->event,.packet.tx_data=(void*)tx};
				efi_ip4_transmit_data*d=(void*)mm_phys_to_virt(tx);
				*d=(efi_ip4_transmit_data){.total_data_length=length,.fragment_count=1};
				memcpy(d->destination_address.Addr,&f->child->remote_address,4);
				d->fragment_table[0]=(efi_ip4_fragment_data){length,(void*)payload};
				status=efi_net_ip4(f->domain,f->child,EFI_NET_IP4_TRANSMIT,args);
			}else if(kind==EFI_NET_CHILD_UDP4){
				efi_udp4_completion_token*t=(void*)mm_phys_to_virt(token);
				*t=(efi_udp4_completion_token){.event=(void*)f->event,.packet.tx_data=(void*)tx};
				efi_udp4_transmit_data*d=(void*)mm_phys_to_virt(tx);
				*d=(efi_udp4_transmit_data){.data_length=length,.fragment_count=1};
				d->fragment_table[0]=(efi_udp4_fragment_data){length,(void*)payload};
				status=efi_net_udp4(f->domain,f->child,EFI_NET_UDP4_TRANSMIT,args);
			}else{
				efi_tcp4_io_token*t=(void*)mm_phys_to_virt(token);
				*t=(efi_tcp4_io_token){.completion_token.event=(void*)f->event,.packet.tx_data=(void*)tx};
				efi_tcp4_transmit_data*d=(void*)mm_phys_to_virt(tx);
				*d=(efi_tcp4_transmit_data){.data_length=length,.fragment_count=1};
				d->fragment_table[0]=(efi_tcp4_fragment_data){length,(void*)payload};
				status=efi_net_tcp4(f->domain,f->child,EFI_NET_TCP4_TRANSMIT,args);
			}
			check(status==EFI_SUCCESS,"backpressure accepts each outstanding transmit token");
			efi_net_request*first=efi_net_request_head(&f->child->tx_queue);
			if(!n)first_buffer=first?first->scratch:NULL;
		}
		efi_net_request*first=efi_net_request_head(&f->child->tx_queue);
		efi_net_request*second=first&&list_next(&first->node)?
			container_of(list_next(&first->node),efi_net_request,node):NULL;
		check(first&&second&&first->scratch==first_buffer&&second->scratch&&
			first->scratch_length==200&&second->scratch_length==7&&
			!memcmp(first->scratch,(char[200]){[0 ... 199]='a'},200)&&
			!memcmp(second->scratch,"bbbbbbb",7),
			"outstanding IP4 UDP4 TCP4 requests retain distinct payloads");
		if(first&&first_buffer!=first->scratch)free(first_buffer);
		fixture_free(f);
	}
}

static void test_route_capacity(void){
	net_fixture*f=fixture_new(EFI_NET_CHILD_IP4);
	if(!check(f!=NULL,"construct route capacity regression fixture"))return;
	ipv4_route_info route={.ifindex=f->dev->ifindex,.netmask=htonl(0xffffff00),.flags=RTF_UP};
	route.destination=htonl(0x0a010100);
	check(!ipv4_route_add_owned(&route,123),"add first snapshot route");
	route.destination=htonl(0x0a010200);
	check(!ipv4_route_add_owned(&route,123),"grow routes between sizing and bounded snapshot");
	struct{efi_ip4_route_table entry;uint64_t canary;}out={.canary=0x123456789abcdef0ULL};
	check(efi_net_route_list(&f->nic,&out.entry,1)==1&&out.canary==0x123456789abcdef0ULL,
		"bounded route snapshot returns only initialized entries");
	size_t written=SIZE_MAX,total=0;
	check(efi_net_route_snapshot(&f->nic,NULL,0,&written,&total)==EFI_BUFFER_TOO_SMALL&&
		!written&&total==2,"route sizing reports incomplete capacity with no written entries");
	memset(&out.entry,0xa5,sizeof(out.entry));
	check(efi_net_route_snapshot(&f->nic,&out.entry,1,&written,&total)==EFI_BUFFER_TOO_SMALL&&
		written==1&&total==2&&out.canary==0x123456789abcdef0ULL,
		"route snapshot itself rejects truncation and bounds written entries and canary");
	efi_ip4_route_table expected={0};
	memcpy(expected.subnet_address.Addr,&route.destination,4);
	memcpy(expected.subnet_mask.Addr,&route.netmask,4);
	check(!memcmp(&out.entry,&expected,sizeof(expected)),"incomplete snapshot initializes every written route field");
	(void)ipv4_route_delete_owned(&route,123);
	route.destination=htonl(0x0a010100);
	(void)ipv4_route_delete_owned(&route,123);
	fixture_free(f);
}

static efi_status routes(net_fixture*f,unsigned kind,bool remove){
	uint64_t args[]={f->child->backing,remove,f->memory+512,f->memory+516,0};
	if(kind==EFI_NET_CHILD_IP4)return efi_net_ip4(f->domain,f->child,EFI_NET_IP4_ROUTES,args);
	if(kind==EFI_NET_CHILD_UDP4)return efi_net_udp4(f->domain,f->child,EFI_NET_UDP4_ROUTES,args);
	return efi_net_tcp4(f->domain,f->child,EFI_NET_TCP4_ROUTES,args);
}

static void resize_routes(efi_net_nic*nic){
	net_fixture*f=nic->dev->private;
	ipv4_route_info route={.ifindex=nic->ifindex,.netmask=htonl(0xffffff00),.flags=RTF_UP};
	f->route_changed=true;
	for(unsigned i=0;i<3;i++){
		route.destination=htonl(0x0a030100+i*256);
		(void)ipv4_route_delete_owned(&route,123);
		if(i<f->route_target&&ipv4_route_add_owned(&route,123))f->route_changed=false;
	}
}

static efi_status route_output(net_fixture*f,unsigned kind){
	uintn_t output=f->memory+512;
	if(!kind){
		uint64_t args[]={f->nic.config_interface,efi_ip4_config2_data_type_interface_info,f->memory+64,output};
		return efi_net_config(f->domain,&f->nic,EFI_NET_CONFIG_GET_DATA,args);
	}
	uint64_t args[]={f->child->backing,0,0,0,0,0};
	args[kind]=output;
	if(kind==1)return efi_net_ip4(f->domain,f->child,EFI_NET_IP4_GET_MODE_DATA,args);
	if(kind==2)return efi_net_udp4(f->domain,f->child,EFI_NET_UDP4_GET_MODE_DATA,args);
	return efi_net_tcp4(f->domain,f->child,EFI_NET_TCP4_GET_MODE_DATA,args);
}

static void poison_routes(efi_net_nic*nic,efi_ip4_route_table*out,size_t capacity){
	net_fixture*f=nic->dev->private;
	f->route_buffer=(void*)out;
	f->route_capacity=capacity;
	memset(out,0xa5,capacity*sizeof(*out)+16);
}

static void test_route_resize(void){
	static const unsigned before[]={1,3,1,0},after[]={3,1,0,3};
	for(unsigned kind=0;kind<4;kind++)for(unsigned trial=0;trial<ARRAY_SIZE(before);trial++){
		net_fixture*f=fixture_new(kind?kind-1:EFI_NET_CHILD_IP4);
		if(!check(f!=NULL,"construct route resize output fixture"))return;
		f->route_target=before[trial];
		resize_routes(&f->nic);
		uintn_t*size=(void*)mm_phys_to_virt(f->memory+64);
		size_t header=kind?sizeof(efi_ip4_mode_data):sizeof(efi_ip4_config2_interface_info);
		size_t capacity=header+before[trial]*sizeof(efi_ip4_route_table);
		*size=capacity;
		uint8_t*output=(void*)mm_phys_to_virt(f->memory+512);
		memset(output,0xa5,512);
		f->route_target=after[trial];
		f->route_changed=false;
		f->nic.test_route_resize=resize_routes;
		if(kind)f->nic.test_route_fill=poison_routes;
		efi_status status=route_output(f,kind);
		log_debug("route resize API %u: %u -> %u status %lx",kind,before[trial],after[trial],(unsigned long)status);
		check(f->route_changed&&!f->nic.test_route_resize,"resize routes after sizing before filling each output");
		if(after[trial]>before[trial]){
			check(status==EFI_BUFFER_TOO_SMALL,"route growth rejects an incomplete configuration or mode snapshot");
			bool untouched=true;
			for(size_t i=0;i<512;i++)if(output[i]!=0xa5)untouched=false;
			check(untouched,"route growth leaves output and adjacent canary untouched");
			if(kind&&f->route_buffer){
				bool canary=true;
				for(size_t i=f->route_capacity*sizeof(efi_ip4_route_table);
					i<f->route_capacity*sizeof(efi_ip4_route_table)+16;i++)
					if(f->route_buffer[i]!=0xa5)canary=false;
				check(canary,"route growth preserves the bounded mode allocation canary");
			}
			if(!kind)check(*size==header+after[trial]*sizeof(efi_ip4_route_table),
				"route growth reports the complete required interface size");
			if(status!=EFI_BUFFER_TOO_SMALL)goto cleanup;
			*size=header+after[trial]*sizeof(efi_ip4_route_table);
			status=route_output(f,kind);
		}
		if(check(status==EFI_SUCCESS,"route resize or retry returns a complete output")){
			size_t count;
			uintn_t table;
			if(kind){
				efi_ip4_mode_data*mode=(void*)output;
				count=mode->route_count;table=(uintn_t)mode->route_table;
			}else{
				efi_ip4_config2_interface_info*info=(void*)output;
				count=info->route_table_size/sizeof(efi_ip4_route_table);table=(uintn_t)info->route_table;
				check(info->route_table_size==after[trial]*sizeof(efi_ip4_route_table)&&
					*size==header+info->route_table_size,"interface route_table_size matches exactly the filled bytes");
			}
			bool entries=count==after[trial]&&!!table==!!count;
			unsigned seen=0;
			if(entries&&table){
				efi_ip4_route_table*entry=(void*)mm_phys_to_virt(table);
				for(size_t i=0;i<count;i++){
					uint32_t destination,mask,gateway;
					memcpy(&destination,entry[i].subnet_address.Addr,4);
					memcpy(&mask,entry[i].subnet_mask.Addr,4);
					memcpy(&gateway,entry[i].gateway_address.Addr,4);
					unsigned index=(ntohl(destination)-0x0a030100)/256;
					if(index>=after[trial]||destination!=htonl(0x0a030100+index*256)||
						mask!=htonl(0xffffff00)||gateway||(seen&(1U<<index)))entries=false;
					else seen|=1U<<index;
				}
			}
			check(entries&&seen==((1U<<after[trial])-1),"route count and every published entry match the resized table");
			bool canary=true;
			size_t end=header+(kind?0:after[trial]*sizeof(efi_ip4_route_table));
			for(size_t i=end;i<512;i++)if(output[i]!=0xa5)canary=false;
			check(canary,"route output preserves every byte beyond the published data");
			if(kind&&f->route_buffer){
				canary=true;
				for(size_t i=after[trial]*sizeof(efi_ip4_route_table);
					i<f->route_capacity*sizeof(efi_ip4_route_table)+16;i++)
					if(f->route_buffer[i]!=0xa5)canary=false;
				check(canary,"mode route fill preserves its unused tail and allocation canary");
			}
			if(kind&&table)(void)efi_domain_free_pool(f->domain,table);
		}
	cleanup:
		f->nic.test_route_resize=NULL;
		f->route_target=0;
		resize_routes(&f->nic);
		fixture_free(f);
	}
}

static void test_route_lifetime(void){
	for(unsigned kind=EFI_NET_CHILD_IP4;kind<=EFI_NET_CHILD_TCP4;kind++){
		net_fixture*f=fixture_new(kind);
		if(!check(f!=NULL,"construct route lifecycle regression fixture"))return;
		uint32_t*subnet=(void*)mm_phys_to_virt(f->memory+512);
		uint32_t*mask=(void*)mm_phys_to_virt(f->memory+516);
		*subnet=htonl(0x0a020100);*mask=htonl(0xffffff00);
		bool ok=true;
		for(unsigned i=0;i<IPV4_ROUTE_MAX+2;i++){
			if(routes(f,kind,false)||routes(f,kind,true)){ok=false;break;}
		}
		check(ok&&!f->child->route_count,"route deletion releases each child ledger slot");
		*subnet=htonl(0x0a020200);
		check(!routes(f,kind,false),"route after ledger reuse is accepted");
		uintn_t handle=f->child->handle;
		check(!efi_net_destroy_child(f->domain,&f->nic,handle),"destroy routing child");
		f->child=NULL;
		check(!efi_net_route_list(&f->nic,NULL,0),"DestroyChild releases every owned route");
		ipv4_route_info leftover={.ifindex=f->dev->ifindex,.destination=*subnet,.netmask=*mask,.flags=RTF_UP};
		(void)ipv4_route_delete(&leftover);
		fixture_free(f);
	}
}

static int datagram_recv(socket*sock,socket_message*message,size_t*received){
	if(sock->private){
		net_fixture*f=sock->private;
		uintn_t token=f->memory;
		(void)efi_domain_protect_owned(f->domain,token,1,efi_bs_data,VM_READ);
	}
	struct sockaddr_in address={.sin_family=AF_INET,.sin_port=htons(7),.sin_addr.s_addr=htonl(0x0a000202)};
	memcpy(message->name.data,&address,sizeof(address));
	message->name.length=sizeof(address);
	memcpy((void*)message->iov[0].base,"data",4);*received=4;
	return 0;
}

static void test_udp_rx_failure(void){
	static const socket_operations ops={.recvmsg=datagram_recv};
	for(unsigned stage=1;stage<=2;stage++){
		net_fixture*f=fixture_new(EFI_NET_CHILD_UDP4);
		if(!check(f!=NULL,"construct UDP allocation failure fixture"))return;
		socket sock={.lock=spinlock_initiator,.ops=&ops};
		f->child->sock=&sock;
		f->child->test_rx_failure=stage;
		efi_udp4_completion_token*token=(void*)mm_phys_to_virt(f->memory);
		*token=(efi_udp4_completion_token){.event=(void*)f->event,.status=EFI_NOT_READY};
		uint64_t args[]={f->child->backing,f->memory};
		efi_status status=efi_net_udp4(f->domain,f->child,EFI_NET_UDP4_RECEIVE,args);
		check(status==EFI_SUCCESS&&!efi_net_request_pending(&f->child->rx_queue)&&
			token->status==EFI_OUT_OF_RESOURCES&&!efi_event_check(f->domain,f->event),
			"accepted UDP receive completes allocation failure once and releases token");
		check(!f->child->rx_buffers,"failed UDP receive leaves no unpublished pool");
		fixture_free(f);
	}
	net_fixture*f=fixture_new(EFI_NET_CHILD_UDP4);
	if(!check(f!=NULL,"construct UDP unpublished output fixture"))return;
	uintn_t original=f->memory,token=0;
	if(!check(!efi_domain_allocate_owned(f->domain,efi_bs_data,1,VM_READ|VM_WRITE,&token),
		"allocate a token with independently mutable permissions")){
		fixture_free(f);
		return;
	}
	f->memory=token;
	socket sock={.lock=spinlock_initiator,.ops=&ops,.private=f};
	f->child->sock=&sock;
	efi_udp4_completion_token*completion=(void*)mm_phys_to_virt(token);
	*completion=(efi_udp4_completion_token){.event=(void*)f->event,.status=EFI_NOT_READY};
	size_t before=f->domain->free_pages;
	uint64_t args[]={f->child->backing,token};
	efi_status status=efi_net_udp4(f->domain,f->child,EFI_NET_UDP4_RECEIVE,args);
	check(status==EFI_SUCCESS&&!efi_net_request_pending(&f->child->rx_queue)&&
		!f->child->rx_buffers&&f->domain->free_pages==before&&!efi_event_check(f->domain,f->event),
		"failed UDP output discards its unpublished receive pool and event");
	(void)efi_domain_free_owned(f->domain,token,1);
	f->memory=original;
	fixture_free(f);
}

static void test_arp_retry(void){
	net_fixture*f=fixture_new(EFI_NET_CHILD_ARP);
	if(!check(f!=NULL,"construct cold ARP regression fixture"))return;
	uint32_t*target=(void*)mm_phys_to_virt(f->memory+512);
	*target=htonl(0x0a000263);
	uint64_t args[]={f->child->backing,f->memory+512,f->event,f->memory+528};
	efi_status status=efi_net_arp(f->domain,f->child,EFI_NET_ARP_REQUEST,args);
	check(status==EFI_NOT_READY&&f->child->arp_pending&&f->state.worker_pending,
		"ARP-only cold request wakes worker without SNP initialization");
	check(f->sent>0,"cold asynchronous ARP transmits a request");
	list_obj_add(&f->state.nics,&f->nic.node);
	check(efi_net_process(&f->state),"pending ARP schedules worker retry without SNP");
	const uint8_t hardware[]={2,3,4,5,6,7};
	check(!ipv4_arp_set(f->dev,*target,hardware,0),"learn cold ARP reply");
	(void)efi_net_process(&f->state);
	check(!f->child->arp_pending&&!efi_event_check(f->domain,f->event)&&
		!memcmp((void*)mm_phys_to_virt(f->memory+528),hardware,ETH_ALEN),
		"ARP-only reply completes and signals the accepted request");
	(void)ipv4_arp_delete(f->dev,*target);
	*target=htonl(0x0a000264);
	f->child->arp_config.retry_count=1;
	f->child->arp_config.retry_timeout=10000;
	check(efi_net_arp(f->domain,f->child,EFI_NET_ARP_REQUEST,args)==EFI_NOT_READY,
		"accept unresolved ARP timeout request");
	task_msleep(20);
	(void)efi_net_process(&f->state);
	check(!f->child->arp_pending&&!efi_event_check(f->domain,f->event)&&
		!memcmp((void*)mm_phys_to_virt(f->memory+528),(uint8_t[ETH_ALEN]){0},ETH_ALEN),
		"unanswered ARP signals completion with a zero hardware address");
	list_obj_strip(&f->state.nics,&f->nic.node);
	fixture_free(f);
}

static void test_dhcp_expiry(void)
{
	net_fixture *f = fixture_new(EFI_NET_CHILD_DHCP4);
	if (!check(f != NULL, "construct DHCP expiry regression fixture"))
		return;
	list_obj_add(&f->state.nics, &f->nic.node);
	f->child->dhcp4_state = 4;
	f->child->dhcp4_lease.address[0] = 10;
	f->child->dhcp4_lease.address[3] = 15;
	f->child->dhcp4_expiry =
		timer_deadline(timer_read_milliseconds(), 60000);
	f->child->dhcp4_renew_at = f->child->dhcp4_expiry;
	uint32_t renewal_delay=efi_net_process(&f->state);
	check(renewal_delay>=59000 && renewal_delay<=60000 &&
		f->child->dhcp4_state==4,
		"idle DHCP lease worker sleeps until renewal without periodic polling");
	f->child->dhcp4_renew_at = timer_deadline(timer_read_milliseconds(), 500);
	uint32_t retry_delay = efi_net_process(&f->state);
	check(retry_delay && retry_delay <= 500,
	      "short DHCP lease wakes before renewal deadline");
	f->child->dhcp4_state = 5;
	f->child->dhcp4_attempts = 4;
	f->child->dhcp4_retry_at = 0;
	f->child->dhcp4_rebind_at = f->child->dhcp4_expiry;
	f->child->sock = (socket *)(uintn_t)1;
	(void)efi_net_process(&f->state);
	check(f->child->dhcp4_state == 4 &&
		      f->child->dhcp4_lease.address[0] == 10 &&
		      !f->child->sock &&
		      f->child->dhcp4_renew_at > timer_read_milliseconds(),
	      "failed DHCP renewal retains an unexpired lease and retries later");
	f->child->dhcp4_expiry = timer_read_milliseconds() - 1;
	(void)efi_net_process(&f->state);
	check(f->child->dhcp4_state == 1 && !f->child->dhcp4_expiry &&
		      !f->child->dhcp4_lease.address[0] &&
		      !f->child->dhcp4_reply_length,
	      "DHCP lease expires without caller polling");
	list_obj_strip(&f->state.nics, &f->nic.node);
	fixture_free(f);
}

static void test_mnp_idle_worker(void)
{
	net_fixture*f=fixture_new(EFI_NET_CHILD_MNP);
	if(!check(f!=NULL,"construct idle MNP worker fixture"))return;
	uintn_t pool=0,event=0;
	check(efi_net_mnp_deliver(f->domain,f->child,64,&pool,&event)==EFI_SUCCESS,
		"retain an unrecycled MNP packet while its caller owns the event");
	list_obj_add(&f->state.nics,&f->nic.node);
	check(efi_net_process(&f->state)==0,
		"an idle MNP recycle event does not keep the network worker polling");
	if(event){
		(void)efi_event_signal(f->domain,event);
		efi_net_rx_recycle(f->domain,f->child);
	}
	if(f->child->rx_buffers)efi_net_rx_clear(f->domain,f->child);
	list_obj_strip(&f->state.nics,&f->nic.node);
	fixture_free(f);
}

static void test_dhcp_infinite_renewal(void)
{
	net_fixture*f=fixture_new(EFI_NET_CHILD_DHCP4);
	if(!check(f!=NULL,"construct DHCP infinite-renewal fixture"))return;
	dhcp_frame_socket frame={.junk_remaining=31};
	socket sock={.ops=&dhcp_frame_socket_ops,.private=&frame};
	memcpy(f->nic.mac,f->dev->dev_addr,ETH_ALEN);
	f->child->dhcp4_xid=0x12345678U;
	f->child->dhcp4_state=5;
	f->child->dhcp4_lease.address[0]=10;
	f->child->dhcp4_lease.address[2]=2;
	f->child->dhcp4_lease.address[3]=15;
	f->child->dhcp4_lease.server[0]=10;
	f->child->dhcp4_lease.server[2]=2;
	f->child->dhcp4_lease.server[3]=2;
	f->child->dhcp4_lease.mask[0]=255;
	f->child->dhcp4_lease.mask[1]=255;
	f->child->dhcp4_lease.mask[2]=255;
	uint64_t now=timer_read_milliseconds();
	f->child->dhcp4_expiry=timer_deadline(now,10000);
	f->child->dhcp4_renew_at=timer_deadline(now,200);
	f->child->dhcp4_rebind_at=timer_deadline(now,5000);
	f->child->dhcp4_retry_at=timer_deadline(now,10000);
	f->child->test_dhcp4_socket=&sock;
	f->child->sock=&sock;
	list_obj_add(&f->state.nics,&f->nic.node);
	check(dhcp_frame_socket_init(&frame,f->child,UINT32_MAX),
		"build an infinite-lease DHCP ACK behind unrelated frames");
	(void)efi_net_process(&f->state);
	check(frame.received==32&&f->child->dhcp4_state==4&&
		f->child->dhcp4_expiry==0&&!f->child->dhcp4_renew_at&&
		!f->child->dhcp4_rebind_at&&!f->child->sock,
		"drain bounded DHCP input and clear old finite timers on an infinite ACK");
	task_msleep(220);
	(void)efi_net_process(&f->state);
	check(f->child->dhcp4_state==4&&!f->child->sock&&!frame.sent,
		"an infinite lease does not re-enter renewal at a stale finite deadline");
	list_obj_strip(&f->state.nics,&f->nic.node);
	f->child->test_dhcp4_socket=NULL;
	fixture_free(f);
}

static void test_dhcp_tx_token_failure(void)
{
	net_fixture*f=fixture_new(EFI_NET_CHILD_DHCP4);
	if(!check(f!=NULL,"construct DHCP token-write failure fixture"))return;
	dhcp_frame_socket frame={0};
	socket sock={.ops=&dhcp_frame_socket_ops,.private=&frame};
	uintn_t reply=0;
	list_obj_add(&f->state.nics,&f->nic.node);
	check(efi_domain_allocate_pool(f->domain,efi_bs_data,64,&reply)==EFI_SUCCESS,
		"allocate a retained DHCP reply before token invalidation");
	check(efi_event_pin(f->domain,f->event,&f->child->dhcp4_tx_event)==EFI_SUCCESS,
		"pin DHCP completion event before token invalidation");
	f->child->sock=&sock;
	f->child->dhcp4_tx_token=UINT64_MAX-64U;
	f->child->dhcp4_tx_reply=reply;
	f->child->dhcp4_tx_deadline=timer_read_milliseconds()-1;
	mutex_lock_uninterruptible(&f->state.lock);
	efi_net_dhcp4_pump(f->child);
	mutex_unlock(&f->state.lock);
	check(!f->child->dhcp4_tx_token&&!f->child->dhcp4_tx_event&&
		!f->child->sock&&!f->child->dhcp4_tx_reply&&
		f->child->dhcp4_result==EFI_INVALID_PARAMETER&&
		efi_event_check(f->domain,f->event)==EFI_SUCCESS,
		"a failed user-token write retires the DHCP transaction and signals completion");
	size_t reply_extent=0;
	efi_status reply_status=efi_domain_pool_extent(f->domain,reply,&reply_extent);
	if(reply_status==EFI_SUCCESS)
		log_error("DHCP reply pool remains allocated: address=%#"FMT_H64
			" extent=%zu",reply,reply_extent);
	check(reply_status!=EFI_SUCCESS,
		"a failed token write frees the retained DHCP reply pool");
	list_obj_strip(&f->state.nics,&f->nic.node);
	fixture_free(f);
}

static void test_mnp_delivered_lifetime(void)
{
	net_fixture *f = fixture_new(EFI_NET_CHILD_MNP);
	if (!check(f != NULL, "construct MNP delivered buffer fixture"))
		return;
	uintn_t pools[EFI_NET_RX_SLOTS] = { 0 };
	uintn_t events[EFI_NET_RX_SLOTS] = { 0 };
	for (size_t index = 0; index < EFI_NET_RX_SLOTS; index++) {
		if (!check(efi_net_mnp_deliver(f->domain, f->child, 64,
					   &pools[index], &events[index]) == EFI_SUCCESS,
			   "allocate MNP delivered buffer"))
			goto done;
	}
	uintn_t extra_pool = 0, extra_event = 0;
	efi_status extra = efi_net_mnp_deliver(f->domain, f->child, 64,
					       &extra_pool, &extra_event);
	check(extra == EFI_NOT_READY, "MNP caps unrecycled delivered buffers");
	if (extra == EFI_SUCCESS)
		efi_net_rx_discard(f->domain, f->child, extra_pool);
	efi_net_child *other = zalloc(sizeof(*other));
	if (check(other != NULL, "allocate second MNP child fixture")) {
		other->kind = EFI_NET_CHILD_MNP;
		other->nic = &f->nic;
		extra = efi_net_mnp_deliver(f->domain, other, 64, &extra_pool,
					    &extra_event);
		check(extra == EFI_NOT_READY, "MNP buffer limit spans children");
		if (extra == EFI_SUCCESS)
			efi_net_rx_discard(f->domain, other, extra_pool);
		free(other);
	}
	uint64_t args[] = { f->child->backing, 0 };
	check(efi_net_mnp(f->domain, f->child, EFI_NET_MNP_CONFIGURE, args) ==
		      EFI_SUCCESS &&
		      efi_event_check(f->domain, events[0]) == EFI_NOT_READY &&
		      !efi_domain_pool_extent(f->domain, pools[0], &(size_t){0}),
	      "MNP reset retains delivered data and recycle event");
	check(efi_net_destroy_child(f->domain, &f->nic, f->child->handle) ==
		      EFI_ACCESS_DENIED,
	      "MNP destroy refuses outstanding delivered data");
	check(efi_event_signal(f->domain, events[0]) == EFI_SUCCESS,
	      "MNP delivered recycle event remains usable after reset");
	efi_net_rx_recycle(f->domain, f->child);
	check(efi_net_mnp_deliver(f->domain, f->child, 64, &extra_pool,
				  &extra_event) == EFI_SUCCESS,
	      "MNP recycle releases delivered buffer capacity");
done:
	if (f->nic.children)
		efi_net_rx_clear(f->domain, f->child);
	fixture_free(f);
}

static void test_mnp_drains_unmatched_frames(void)
{
	net_fixture*f=fixture_new(EFI_NET_CHILD_MNP);
	if(!check(f!=NULL,"construct MNP bounded-receive fixture"))return;
	dhcp_frame_socket frames={.junk_remaining=31};
	socket sock={.ops=&dhcp_frame_socket_ops,.private=&frames};
	efi_managed_network_completion_token*token=
		(void*)mm_phys_to_virt(f->memory+2300);
	uint8_t source[ETH_ALEN]={0x52,0x55,0,0,2,2};
	uint8_t payload[8]={1,2,3,4,5,6,7,8};
	memzero(token,sizeof(*token));
	memcpy(f->nic.mac,f->dev->dev_addr,ETH_ALEN);
	token->event=(efi_event)f->event;
	f->child->mnp_config=(efi_managed_network_config_data){
		.enable_unicast_receive=1,.protocol_type_filter=0x0800,
	};
	memcpy(frames.frame,f->nic.mac,ETH_ALEN);
	memcpy(frames.frame+ETH_ALEN,source,ETH_ALEN);
	frames.frame[12]=8,frames.frame[13]=0;
	memcpy(frames.frame+EFI_NET_ETH_HEADER,payload,sizeof(payload));
	frames.length=EFI_NET_ETH_HEADER+sizeof(payload);
	f->child->sock=&sock;
	list_obj_add(&f->state.nics,&f->nic.node);
	uint64_t args[]={f->child->backing,f->memory+2300};
	efi_status status=efi_net_mnp(f->domain,f->child,EFI_NET_MNP_RECEIVE,args);
	check(status==EFI_SUCCESS&&frames.received==32&&
		efi_event_check(f->domain,f->event)==EFI_SUCCESS&&token->packet.rx_data,
		"MNP drains unrelated frames until its accepted packet is ready");
	if(token->packet.rx_data){
		uintn_t pool=(uintn_t)token->packet.rx_data;
		efi_managed_network_receive_data*rx=
			(void*)mm_phys_to_virt(pool);
		uintn_t recycle=(uintn_t)rx->recycle_event;
		check(rx->packet_length==frames.length&&
			!memcmp((void*)mm_phys_to_virt((uintn_t)rx->packet_data),payload,sizeof(payload)),
			"MNP publishes the accepted frame after draining preceding traffic");
		(void)efi_event_signal(f->domain,recycle);
		efi_net_rx_recycle(f->domain,f->child);
	}
	list_obj_strip(&f->state.nics,&f->nic.node);
	f->child->sock=NULL;
	fixture_free(f);
}

static void test_mnp_delivered_on_removal(void)
{
	net_fixture *f = fixture_new(EFI_NET_CHILD_MNP);
	if (!check(f != NULL, "construct MNP removal fixture"))
		return;
	uintn_t pool = 0, event = 0;
	if (!check(efi_net_mnp_deliver(f->domain, f->child, 64, &pool, &event) ==
			   EFI_SUCCESS,
		   "allocate MNP buffer before removal"))
		goto done;
	memset((void *)mm_phys_to_virt(pool), 0xa5, 64);
	efi_net_children_clear(f->domain, &f->nic);
	check(!efi_domain_pool_extent(f->domain, pool, &(size_t){0}) &&
		      ((uint8_t *)mm_phys_to_virt(pool))[0] == 0xa5 &&
		      efi_event_check(f->domain, event) == EFI_NOT_READY,
	      "orphan transfer retains caller data without allocation");
	check(efi_event_signal(f->domain, event) == EFI_SUCCESS,
	      "MNP recycle event survives NIC removal");
	check(f->state.mnp_rx_count == 1,
	      "orphan transfer preserves delivered buffer accounting");
	(void)efi_net_process(&f->state);
	check(efi_domain_pool_extent(f->domain, pool, &(size_t){0}) != 0 &&
		      f->state.mnp_rx_count == 0,
	      "MNP recycle releases buffer and clears accounting");
done:
	fixture_free(f);
}

static void test_arp_invalid_completion(void){
	for(unsigned trial=0;trial<5;trial++){
		net_fixture*f=fixture_new(EFI_NET_CHILD_ARP);
		if(!check(f!=NULL,"construct ARP invalid completion fixture"))return;
		uint32_t*target=(void*)mm_phys_to_virt(f->memory+512);
		*target=htonl(0x0a000270+trial);
		uint8_t*output=(void*)mm_phys_to_virt(f->memory+528);
		memset(output,0xa5,ETH_ALEN);
		uint64_t args[]={f->child->backing,f->memory+512,f->event,f->memory+528};
		check(efi_net_arp(f->domain,f->child,EFI_NET_ARP_REQUEST,args)==EFI_NOT_READY,
			"accept ARP request before completion failure");
		list_obj_add(&f->state.nics,&f->nic.node);
		efi_domain_event*pin=f->child->arp_event;
		spinlock_lock(&f->domain->event_lock);
		pin->refs++;
		spinlock_unlock(&f->domain->event_lock);
		unsigned sent=f->sent;
		if(trial==0){
			check(efi_event_close(f->domain,f->event)==EFI_SUCCESS,"close an accepted ARP event");
			f->event=0;
		}else if(trial==1)f->child->arp_hardware_address=1;
		else if(trial==2){
			check(!netdev_set_flags(f->dev,NETDEV_F_NOARP,NETDEV_F_NOARP),
				"disable ARP after accepting a request");
			f->child->arp_retry_at=0;
		}else if(trial==3){
			spinlock_lock(&f->domain->event_lock);
			pin->closed=true;
			spinlock_unlock(&f->domain->event_lock);
		}else{
			const uint8_t hardware[]={2,3,4,5,6,7};
			check(!ipv4_arp_set(f->dev,*target,hardware,0),"learn ARP reply before failed output write");
			f->child->arp_hardware_address=1;
		}
		check(!efi_net_process(&f->state)&&!f->child->arp_pending&&!f->child->arp_event&&
			!f->child->arp_event_handle&&!f->child->arp_hardware_address&&!f->child->arp_attempts&&
			!f->child->arp_retry_at,"unusable ARP completion clears pending state and stops worker retry");
		check(f->sent==sent,"unusable ARP completion sends no more requests");
		check(trial==2||!memcmp(output,(uint8_t[ETH_ALEN]){0xa5,0xa5,0xa5,0xa5,0xa5,0xa5},ETH_ALEN),
			"invalid ARP output or event leaves caller hardware bytes unchanged");
		spinlock_lock(&f->domain->event_lock);
		unsigned refs=pin->refs;
		spinlock_unlock(&f->domain->event_lock);
		check(refs==(trial==0?1U:2U),"failed ARP completion releases its event pin exactly once");
		efi_event_release(f->domain,pin);
		list_obj_strip(&f->state.nics,&f->nic.node);
		fixture_free(f);
	}
}

static void test_arp_request_errors(void){
	net_fixture*f=fixture_new(EFI_NET_CHILD_ARP);
	if(!check(f!=NULL,"construct ARP request error fixture"))return;
	spinlock_lock(&f->dev->lock);
	f->dev->tx_queue_len=0;
	spinlock_unlock(&f->dev->lock);
	uint32_t*target=(void*)mm_phys_to_virt(f->memory+512);
	*target=htonl(0x0a000278);
	uint8_t*output=(void*)mm_phys_to_virt(f->memory+528);
	memset(output,0xa5,ETH_ALEN);
	uint64_t args[]={f->child->backing,f->memory+512,f->event,f->memory+528};
	f->xmit_error=EIO;
	check(efi_net_arp(f->domain,f->child,EFI_NET_ARP_REQUEST,args)==EFI_DEVICE_ERROR&&
		!f->child->arp_pending&&!f->child->arp_event&&efi_event_check(f->domain,f->event)==EFI_NOT_READY,
		"initial ARP send failure returns an error without accepting or signaling work");
	(void)efi_net_arp(f->domain,f->child,EFI_NET_ARP_CANCEL,(uint64_t[]){f->child->backing,0,0});
	(void)efi_event_check(f->domain,f->event);
	args[2]=0;
	check(efi_net_arp(f->domain,f->child,EFI_NET_ARP_REQUEST,args)==EFI_DEVICE_ERROR,
		"synchronous ARP send failure returns its error");
	f->xmit_error=0;
	unsigned sent=f->sent;
	check(efi_net_arp(f->domain,f->child,EFI_NET_ARP_REQUEST,args)==EFI_NOT_READY&&f->sent>sent&&
		!f->child->arp_pending&&!memcmp(output,(uint8_t[ETH_ALEN]){0xa5,0xa5,0xa5,0xa5,0xa5,0xa5},ETH_ALEN),
		"ARP without an event sends a request and reports not ready without publishing hardware bytes");
	fixture_free(f);
}

static int net_regression(void){
	passed=failed=0;
	test_dhcp_frame_fields();
	test_ip4_layout();
	test_queued_transmit();
	test_route_capacity();
	test_route_resize();
	test_route_lifetime();
	test_udp_rx_failure();
	test_arp_retry();
	test_dhcp_expiry();
	test_mnp_idle_worker();
	test_dhcp_infinite_renewal();
	test_dhcp_tx_token_failure();
	test_mnp_delivered_lifetime();
	test_mnp_drains_unmatched_frames();
	test_mnp_delivered_on_removal();
	test_request_publish_race();
	test_dhcp_sync_protocol();
#ifdef CONFIG_SELFTEST
	test_dhcp4_body_read_leak();
#endif
	test_arp_invalid_completion();
	test_arp_request_errors();
	log_info("EFI network regression self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_net_regression,"efi-net-regression",
	"EFI network allocation queue route and ARP regressions",net_regression,SELFTEST_DEFAULT);
