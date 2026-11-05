/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "efi-net-regression"
#include"../../uefi/providers/network/network-private.h"
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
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
}net_fixture;

static unsigned passed,failed;

static bool check(bool ok,const char*what){
	if(ok)passed++;
	else failed++,log_error("FAIL: %s",what);
	return ok;
}

static int test_xmit(net_device*dev,const void*data,size_t length){
	(void)data;(void)length;
	net_fixture*f=dev->private;
	f->sent++;
	return 0;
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
	if(netdev_register(f->dev))goto fail;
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
	efi_protocol_binding bindings[]={
		{gEfiIp4ServiceBindingProtocolGuid,f->memory+2048},
		{gEfiUdp4ServiceBindingProtocolGuid,f->memory+2064},
		{gEfiTcp4ServiceBindingProtocolGuid,f->memory+2080},
		{gEfiArpServiceBindingProtocolGuid,f->memory+2096},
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
	(void)sock;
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
	list_obj_strip(&f->state.nics,&f->nic.node);
	fixture_free(f);
}

static int net_regression(void){
	passed=failed=0;
	test_ip4_layout();
	test_queued_transmit();
	test_route_capacity();
	test_route_lifetime();
	test_udp_rx_failure();
	test_arp_retry();
	log_info("EFI network regression self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_net_regression,"efi-net-regression",
	"EFI network allocation queue route and ARP regressions",net_regression,SELFTEST_DEFAULT);
