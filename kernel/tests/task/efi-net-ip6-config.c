// SPDX-License-Identifier: LGPL-3.0-or-later

#define TAG "efi-net-ip6-config"
#include"../../network/ipv6/ipv6-private.h"
#include"../../uefi/execution/execution-private.h"
#include"../../uefi/providers/network/network-private.h"
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static int dummy_xmit(net_device*,const void*,size_t){
	return 0;
}

static net_device*test_device(const char*name,uint8_t id){
	static const net_device_ops ops={.start_xmit=dummy_xmit};
	net_device*dev=netdev_alloc(0,name,&ops);
	if(!dev)return NULL;
	dev->type=ARPHRD_ETHER;
	dev->flags=NETDEV_F_MULTICAST|NETDEV_F_NOARP;
	dev->addr_len=ETH_ALEN;
	dev->mtu=1500;
	memcpy(dev->dev_addr,(uint8_t[]){0x02,0,0,0,0xee,id},ETH_ALEN);
	if(!netdev_register(dev))return dev;
	netdev_put(dev);
	return NULL;
}

static bool seed_dns(net_device*dev,const struct in6_addr*server,const struct in6_addr*router,uint32_t lifetime){
	struct ipv6hdr ip={
		.hop_limit=255,.saddr=*router,.daddr={.s6_addr={0xff,2,[15]=1}},
	};
	struct{
		struct nd_router_advert ra;
		uint8_t dns[24];
	}packet={
		.ra={.nd_ra_type=ND_ROUTER_ADVERT,.nd_ra_router_lifetime=htons(600)},
		.dns={ND_OPT_RDNSS,3},
	};
	lifetime=htonl(lifetime);
	memcpy(packet.dns+4,&lifetime,sizeof(lifetime));
	memcpy(packet.dns+8,server,sizeof(*server));
	return ipv6_ra_input(dev,&ip,&packet,sizeof(packet),NULL)==0;
}

static uintn_t find_handle(efi_domain*domain,net_device*dev){
	selftest_wait_loop("publish the IPv6 selftest NIC"){
		efi_net_state*state=efi_provider_state(domain,EFI_PROVIDER_NETWORK);
		uintn_t handle=0;
		if(state){
			mutex_lock_uninterruptible(&state->lock);
			for(list*l=list_first(state->nics);l;l=list_next(l)){
				container_val(nic,l,efi_net_nic,node);
				if(nic->dev==dev){handle=nic->handle;break;}
			}
			mutex_unlock(&state->lock);
		}
		if(handle)return handle;
		task_msleep(1);
	}
}

static efi_status get(efi_domain*domain,uintn_t interface,efi_ip6_config_data_type type,uintn_t size,uintn_t buffer){
	uint64_t args[]={interface,type,size,buffer};
	return efi_provider_invoke(domain,EFI_PROVIDER_NETWORK,EFI_NET_IP6_CONFIG_GET,args);
}

static efi_status notify(efi_domain*domain,uintn_t interface,unsigned method,efi_ip6_config_data_type type,uintn_t event){
	uint64_t args[]={interface,type,event,0};
	return efi_provider_invoke(domain,EFI_PROVIDER_NETWORK,method,args);
}

static unsigned notify_count(efi_net_state*state){
	unsigned count=0;
	if(!state)return 0;
	mutex_lock_uninterruptible(&state->lock);
	for(list*l=list_first(state->nics);l;l=list_next(l)){
		container_val(nic,l,efi_net_nic,node);
		for(size_t i=0;i<efi_ip6_config_maximum;i++)
			if(nic->ip6_notify[i])count+=list_count(nic->ip6_notify[i]);
	}
	mutex_unlock(&state->lock);
	return count;
}

static bool wait_notify(efi_domain*domain,uintn_t event){
	uint64_t deadline=timer_read_milliseconds()+500;
	while(timer_read_milliseconds()<deadline){
		if(efi_event_check(domain,event)==EFI_SUCCESS){
			return true;
		}
		task_msleep(1);
	}
	return false;
}

static void output_boundary(efi_domain*domain,uintn_t interface,uintn_t memory,uintn_t*size){
	const efi_ip6_config_data_type policy=efi_ip6_config_policy;
	const uintn_t end=VIRT_USER_STACK_TOP-VIRT_USER_STACK_SIZE;
	const uintn_t page=end-PAGE_SIZE;
	uint8_t canary=0x5a,readback=0;
	uintn_t mapped=0;
	int r=mm_map_area_unmapped(domain->mm,page,PAGE_SIZE,
		VM_READ|VM_WRITE,VM_FIXED|VM_ANON|VM_PRIVATE,NULL,0,&mapped);
	if(!check(!r&&mapped==page&&!efi_provider_user_range(domain->mm,end,1,VM_WRITE)&&
		!mm_write_user(domain->mm,end-1,&canary,1),"map a user page followed by a hole"))return;

	*size=1;
	check(get(domain,interface,policy,memory,end-1)==EFI_BUFFER_TOO_SMALL&&
		*size==sizeof(efi_ip6_config_policy_value)&&
		!mm_copy_from_user(domain->mm,&readback,end-1,1)&&readback==canary,
		"one-byte probe at the guest boundary only writes the required size");
	*size=2;
	check(get(domain,interface,policy,memory,end-1)==EFI_INVALID_PARAMETER&&*size==2&&
		!mm_copy_from_user(domain->mm,&readback,end-1,1)&&readback==canary,
		"reject a short declared data range crossing the guest boundary");

	uintn_t query=0;
	check(!mm_write_user(domain->mm,end-sizeof(query),&query,sizeof(query))&&
		get(domain,interface,policy,end-sizeof(query),0)==EFI_BUFFER_TOO_SMALL&&
		!mm_copy_from_user(domain->mm,&query,end-sizeof(query),sizeof(query))&&
		query==sizeof(efi_ip6_config_policy_value),"write the required size at the exact guest boundary");
	check(!mm_write_user(domain->mm,end-1,&canary,1)&&
		get(domain,interface,policy,end-1,0)==EFI_INVALID_PARAMETER&&
		!mm_copy_from_user(domain->mm,&readback,end-1,1)&&readback==canary,
		"reject a size output crossing the guest boundary without a partial write");
	*size=1;
	check(get(domain,interface,policy,UINTN_MAX-sizeof(*size)/2,0)==EFI_INVALID_PARAMETER&&
		*size==1,"reject an overflowing size output without writing it");
}

typedef struct output_copy_test{
	efi_domain*domain;
	uintn_t data_page;
	unsigned steps;
	bool fail_data;
	bool ordered;
}output_copy_test;

static void output_copy_hook(void*context,efi_ip6_config_copy_step step){
	output_copy_test*test=context;
	uint8_t value=0;
	if(step==EFI_IP6_CONFIG_COPY_SIZE&&test->steps==0){
		test->steps=1;
		if(test->fail_data){
			if(mm_unmap_area(test->domain->mm,test->data_page,PAGE_SIZE))test->ordered=false;
		}else{
			int r=mm_copy_from_user(test->domain->mm,&value,test->data_page,1);
			if(r||value!=0xa5){
				log_error("output copy hook read=%d value=%02x",r,value);
				test->ordered=false;
			}
		}
	}else if(step==EFI_IP6_CONFIG_COPY_DATA&&test->steps==1){
		test->steps=2;
	}else test->ordered=false;
}

static void output_copy_tests(efi_domain*domain,uintn_t interface){
	const efi_ip6_config_data_type policy=efi_ip6_config_policy;
	uintn_t pages=0;
	if(check(!mm_map_area_unmapped(domain->mm,0,2*PAGE_SIZE,VM_READ|VM_WRITE,
		VM_ANON|VM_PRIVATE,NULL,0,&pages),"map separate size and data pages")){
		uintn_t size_page=pages,data_page=pages+PAGE_SIZE;
		uint8_t data=0xa5;
		uintn_t actual=sizeof(efi_ip6_config_policy_value);
		output_copy_test test={.domain=domain,.data_page=data_page,.ordered=true};
		check(!mm_write_user(domain->mm,data_page,&data,1)&&
			!mm_write_user(domain->mm,size_page,&actual,sizeof(actual)),
			"prepare the output publication test");
		efi_net_ip6_config_set_test_copy_hook(output_copy_hook,&test);
		efi_status status=get(domain,interface,policy,size_page,data_page);
		actual=0;
		if(mm_copy_from_user(domain->mm,&actual,size_page,sizeof(actual)))actual=UINTN_MAX;
		if(status!=EFI_SUCCESS||test.steps!=2||!test.ordered||
			actual!=sizeof(efi_ip6_config_policy_value))
			log_error("output order status=%llx steps=%u ordered=%u size=%llu",
				(unsigned long long)status,test.steps,test.ordered,
				(unsigned long long)actual);
		check(status==EFI_SUCCESS&&
			test.steps==2&&test.ordered&&actual==sizeof(efi_ip6_config_policy_value),
			"publish the size before the data");
		efi_net_ip6_config_set_test_copy_hook(NULL,NULL);
		(void)mm_unmap_area(domain->mm,size_page,2*PAGE_SIZE);
	}
	if(!check(!mm_map_area_unmapped(domain->mm,0,2*PAGE_SIZE,VM_READ|VM_WRITE,
		VM_ANON|VM_PRIVATE,NULL,0,&pages),"remap size and data pages"))return;
	uintn_t size_page=pages,data_page=pages+PAGE_SIZE;
	uint8_t data=0xa5;
	uintn_t actual=sizeof(efi_ip6_config_policy_value);
	output_copy_test fail={.domain=domain,.data_page=data_page,.fail_data=true,.ordered=true};
	check(!mm_write_user(domain->mm,data_page,&data,1)&&
		!mm_write_user(domain->mm,size_page,&actual,sizeof(actual)),
		"prepare the output rollback test");
	efi_net_ip6_config_set_test_copy_hook(output_copy_hook,&fail);
	efi_status status=get(domain,interface,policy,size_page,data_page);
	actual=0;
	if(mm_copy_from_user(domain->mm,&actual,size_page,sizeof(actual)))actual=UINTN_MAX;
	if(status!=EFI_INVALID_PARAMETER||fail.steps!=1||!fail.ordered||
		actual!=sizeof(efi_ip6_config_policy_value))
		log_error("output rollback status=%llx steps=%u ordered=%u size=%llu",
			(unsigned long long)status,fail.steps,fail.ordered,
			(unsigned long long)actual);
	check(status==EFI_INVALID_PARAMETER&&
		fail.steps==1&&fail.ordered&&actual==sizeof(efi_ip6_config_policy_value),
		"roll the published size back when the data copy faults");
	efi_net_ip6_config_set_test_copy_hook(NULL,NULL);
	(void)mm_unmap_area(domain->mm,size_page,2*PAGE_SIZE);
}

static uint32_t load_u32(const void*base,size_t offset){
	uint32_t value=0;
	memcpy(&value,(const uint8_t*)base+offset,sizeof(value));
	return value;
}

static uintn_t load_pointer(const void*base,size_t offset,unsigned bytes){
	if(bytes==4)return load_u32(base,offset);
	uint64_t value=0;
	memcpy(&value,(const uint8_t*)base+offset,sizeof(value));
	return value;
}

static void interface_abi(efi_domain*domain,uintn_t interface,uintn_t memory,uintn_t buffer,uintn_t*size,unsigned bytes){
	efi_ip6_config_interface_info*info=(void*)mm_phys_to_virt(buffer);
	unsigned saved=domain->abi_pointer_bytes;
	uintn_t header=bytes==8?136:120,address_pointer=bytes==8?112:108;
	uintn_t route_count_offset=bytes==8?120:112,route_pointer=bytes==8?128:116;
	domain->abi_pointer_bytes=bytes;
	*size=4096-sizeof(*size);
	efi_status status=get(domain,interface,efi_ip6_config_interface,memory,buffer);
	uint32_t address_count=load_u32(info,104),route_count=load_u32(info,route_count_offset);
	uintn_t address_offset=header;
	uintn_t route_offset=address_offset+address_count*sizeof(efi_ip6_address_info);
	uintn_t required=route_offset+route_count*sizeof(efi_ip6_route_table);
	bool ok=status==EFI_SUCCESS&&*size==required&&
		load_pointer(info,address_pointer,bytes)==(address_count?buffer+address_offset:0)&&
		load_pointer(info,route_pointer,bytes)==(route_count?buffer+route_offset:0);
	domain->abi_pointer_bytes=saved;
	check(ok,bytes==4?"encode 32-bit IPv6 interface pointers":"encode 64-bit IPv6 interface pointers");
}

static void output_semantics(efi_domain*domain,uintn_t interface,uintn_t memory,uintn_t buffer,uintn_t*size){
	const efi_ip6_config_data_type policy=efi_ip6_config_policy;
	*size=0;
	check(get(domain,interface,policy,memory,UINTN_MAX)==EFI_BUFFER_TOO_SMALL&&
		*size==sizeof(efi_ip6_config_policy_value),
		"a non-NULL data pointer is ignored when DataSize is zero");
	*size=0;
	check(get(domain,interface,policy,memory,0)==EFI_BUFFER_TOO_SMALL&&
		*size==sizeof(efi_ip6_config_policy_value),
		"a NULL data pointer probes the size when DataSize is zero");
	*size=sizeof(efi_ip6_config_policy_value);
	check(get(domain,interface,policy,memory,0)==EFI_INVALID_PARAMETER&&
		*size==sizeof(efi_ip6_config_policy_value),
		"a NULL data pointer is rejected when DataSize is nonzero");
	output_copy_tests(domain,interface);
	interface_abi(domain,interface,memory,buffer,size,4);
	interface_abi(domain,interface,memory,buffer,size,8);
}

static int selftest(void){
	static const struct in6_addr address={.s6_addr={0x20,1,0x0d,0xb8,0,0x12,[15]=2}};
	static const struct in6_addr prefix={.s6_addr={0x20,1,0x0d,0xb8,0,0x12}};
	static const struct in6_addr unusable={.s6_addr={0x20,1,0x0d,0xb8,0,0x99,[15]=2}};
	static const struct in6_addr foreign={.s6_addr={0x20,1,0x0d,0xb8,0,0x34,[15]=3}};
	static const struct in6_addr router={.s6_addr={0xfe,0x80,[15]=1}};
	static const struct in6_addr dns={.s6_addr={0x20,1,0x0d,0xb8,0,0x11,[15]=0x53}};
	static const struct in6_addr foreign_dns={.s6_addr={0x20,1,0x0d,0xb8,0,0x33,[15]=0x53}};
	static const struct in6_addr dynamic={.s6_addr={0x20,1,0x0d,0xb8,0,0x77,[15]=4}};
	passed=failed=0;
	net_device*dev=test_device("efi6test0",1);
	net_device*other=test_device("efi6test1",2);
	efi_domain*domain=NULL;
	efi_net_state*state=NULL;
	uintn_t interface_event=0,dns_event=0,policy_event=0,removed_event=0;
	uintn_t memory=0;
	if(!check(dev&&other,"register two independent IPv6 NICs"))goto done;
	if(!check(!ipv6_address_add(dev,&address,64,IPV6_ADDRESS_F_PERMANENT)&&
		!ipv6_address_add(dev,&unusable,64,IPV6_ADDRESS_F_DADFAILED)&&
		!ipv6_address_add(other,&foreign,64,IPV6_ADDRESS_F_PERMANENT),
		"install usable, duplicate and foreign IPv6 addresses"))goto done;
	if(!check(seed_dns(dev,&dns,&router,600)&&seed_dns(other,&foreign_dns,&router,600),
		"learn separate router and DNS data from the native IPv6 stack"))goto done;
	domain=efi_domain_create(10,EFI_EXECUTION_AUTO);
	if(!check(domain&&!efi_execution_tables_create(domain),"create an IPv6 configuration EFI domain"))goto done;
	uintn_t handle=find_handle(domain,dev),interface=0;
	if(!check(handle&&efi_protocol_lookup(domain,handle,&gEfiIp6ConfigProtocolGuid,&interface)==EFI_SUCCESS,
		"locate Ip6Config on the selected NIC"))goto done;
	state=efi_provider_state(domain,EFI_PROVIDER_NETWORK);
	if(!check(state&&!efi_event_create(domain,0,0,0,0,&interface_event)&&
		!efi_event_create(domain,0,0,0,0,&dns_event)&&
		!efi_event_create(domain,0,0,0,0,&policy_event)&&
		!efi_event_create(domain,0,0,0,0,&removed_event),
		"create Ip6Config notification events"))goto done;
	check(notify(domain,interface,EFI_NET_IP6_CONFIG_REGISTER,efi_ip6_config_interface,interface_event)==EFI_SUCCESS&&
		notify(domain,interface,EFI_NET_IP6_CONFIG_REGISTER,efi_ip6_config_dns_server,dns_event)==EFI_SUCCESS&&
		notify(domain,interface,EFI_NET_IP6_CONFIG_REGISTER,efi_ip6_config_policy,policy_event)==EFI_SUCCESS,
		"register notifications for IPv6 addresses, DNS and policy");
	check(efi_event_check(domain,interface_event)==EFI_NOT_READY&&
		efi_event_check(domain,dns_event)==EFI_NOT_READY&&
		efi_event_check(domain,policy_event)==EFI_NOT_READY,
		"registration alone does not signal Ip6Config events");
	if(!check(!efi_domain_allocate_pool(domain,efi_bs_data,4096,&memory),"allocate a guest query buffer"))goto done;
	uintn_t*size=(void*)mm_phys_to_virt(memory);
	uintn_t buffer=memory+sizeof(*size);
	efi_ip6_config_interface_info*info=(void*)mm_phys_to_virt(buffer);
	*size=4096-sizeof(*size);
	if(check(get(domain,interface,efi_ip6_config_interface,memory,buffer)==EFI_SUCCESS&&
		info->address_info_count<=2&&info->route_count<=3&&
		info->address_info==(void*)(buffer+sizeof(*info))&&
		info->route_table==(void*)(buffer+sizeof(*info)+info->address_info_count*sizeof(efi_ip6_address_info)),
		"retrieve inline address and route lists from the chosen NIC")){
		bool present=false,hidden=true,onlink=false,default_route=false;
		efi_ip6_address_info*addresses=(void*)(info+1);
		efi_ip6_route_table*routes=(void*)(addresses+info->address_info_count);
		for(size_t i=0;i<info->address_info_count;i++){
			efi_ip6_address_info*a=&addresses[i];
			if(!memcmp(a->address.Addr,&address,sizeof(address))&&a->prefix_length==64)present=true;
			if(!memcmp(a->address.Addr,&foreign,sizeof(foreign))||
				!memcmp(a->address.Addr,&unusable,sizeof(unusable)))hidden=false;
		}
		for(size_t i=0;i<info->route_count;i++){
			efi_ip6_route_table*r=&routes[i];
			if(r->prefix_length==64&&!memcmp(r->destination.Addr,&prefix,sizeof(prefix))&&
				!memcmp(r->gateway.Addr,(uint8_t[16]){0},16))onlink=true;
			if(!r->prefix_length&&!memcmp(r->gateway.Addr,&router,sizeof(router)))default_route=true;
		}
		check(present&&hidden&&onlink&&default_route,"only usable local addresses and native routes are visible");
	}
	*size=0;
	check(get(domain,interface,efi_ip6_config_dns_server,memory,0)==EFI_BUFFER_TOO_SMALL&&
		*size==sizeof(dns)&&get(domain,interface,efi_ip6_config_dns_server,memory,buffer)==EFI_SUCCESS&&
		!memcmp(info,&dns,sizeof(dns)),"report only DNS learned by the selected NIC");
	*size=sizeof(dns);
	check(get(domain,interface,efi_ip6_config_dns_server,memory,memory)==EFI_INVALID_PARAMETER&&
		*size==sizeof(dns),"reject overlapping size and data outputs");
	output_boundary(domain,interface,memory,size);
	output_semantics(domain,interface,memory,buffer,size);
	check(!ipv6_address_add(dev,&dynamic,64,IPV6_ADDRESS_F_PERMANENT),
		"add an address for the Ip6Config notification test");
	efi_net_wake(state);
	check(wait_notify(domain,interface_event),
		"an IPv6 address change signals the interface notification");
	check(efi_event_check(domain,dns_event)==EFI_NOT_READY,
		"an address change leaves the DNS notification clear");
	check(!ipv6_address_delete(dev,&dynamic),
		"remove the address used by the notification test");
	efi_net_wake(state);
	(void)efi_event_check(domain,interface_event);
	*size=0;
	check(seed_dns(dev,&dns,&router,0),
		"withdraw the DNS entry for the notification test");
	efi_net_wake(state);
	check(wait_notify(domain,dns_event),
		"a DNS withdrawal signals the DNS notification");
	check(efi_event_check(domain,policy_event)==EFI_NOT_READY,
		"registry changes leave the policy notification clear");
	check(notify(domain,interface,EFI_NET_IP6_CONFIG_UNREGISTER,efi_ip6_config_interface,interface_event)==EFI_SUCCESS&&
		notify(domain,interface,EFI_NET_IP6_CONFIG_UNREGISTER,efi_ip6_config_dns_server,dns_event)==EFI_SUCCESS&&
		notify(domain,interface,EFI_NET_IP6_CONFIG_UNREGISTER,efi_ip6_config_policy,policy_event)==EFI_SUCCESS,
		"unregister every Ip6Config notification");
	check(notify_count(state)==0,"unregister releases every Ip6Config event");
	check(get(domain,interface,efi_ip6_config_dns_server,memory,0)==EFI_NOT_FOUND&&*size==0,
		"withdrawn DNS does not leak a different NIC's entry");
	check(notify(domain,interface,EFI_NET_IP6_CONFIG_REGISTER,efi_ip6_config_policy,removed_event)==EFI_SUCCESS&&
		notify_count(state)==1,"register an event for NIC teardown");
	check(!netdev_unregister(dev)&&!efi_providers_refresh(domain),"remove the NIC and refresh protocol discovery");
	selftest_wait_loop("unpublish Ip6Config on the detached NIC"){
		uintn_t detached=0;
		if(efi_protocol_lookup(domain,handle,&gEfiIp6ConfigProtocolGuid,&detached)!=EFI_SUCCESS)break;
		task_msleep(1);
	}
	check(notify_count(state)==0,"NIC teardown releases every Ip6Config event");
	check(get(domain,interface,efi_ip6_config_interface,memory,0)==EFI_INVALID_PARAMETER,
		"reject a stale interface after detachment");
done:
	if(interface_event)(void)efi_event_close(domain,interface_event);
	if(dns_event)(void)efi_event_close(domain,dns_event);
	if(policy_event)(void)efi_event_close(domain,policy_event);
	if(removed_event)(void)efi_event_close(domain,removed_event);
	if(domain){
		if(memory)(void)efi_domain_free_pool(domain,memory);
		check(!efi_domain_destroy(domain),"destroy the IPv6 EFI domain");
		efi_domain_unref(domain);
	}
	if(other){
		if(other->registered)(void)netdev_unregister(other);
		netdev_put(other);
	}
	if(dev){
		if(dev->registered)(void)netdev_unregister(dev);
		netdev_put(dev);
	}
	log_info("EFI IPv6 configuration self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_net_ip6_config,"efi-net-ip6-config",
	"IPv6 Configuration protocol and netdevice scope",selftest,SELFTEST_EXPLICIT);
