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

static int selftest(void){
	static const struct in6_addr address={.s6_addr={0x20,1,0x0d,0xb8,0,0x12,[15]=2}};
	static const struct in6_addr prefix={.s6_addr={0x20,1,0x0d,0xb8,0,0x12}};
	static const struct in6_addr unusable={.s6_addr={0x20,1,0x0d,0xb8,0,0x99,[15]=2}};
	static const struct in6_addr foreign={.s6_addr={0x20,1,0x0d,0xb8,0,0x34,[15]=3}};
	static const struct in6_addr router={.s6_addr={0xfe,0x80,[15]=1}};
	static const struct in6_addr dns={.s6_addr={0x20,1,0x0d,0xb8,0,0x11,[15]=0x53}};
	static const struct in6_addr foreign_dns={.s6_addr={0x20,1,0x0d,0xb8,0,0x33,[15]=0x53}};
	passed=failed=0;
	net_device*dev=test_device("efi6test0",1);
	net_device*other=test_device("efi6test1",2);
	efi_domain*domain=NULL;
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
	*size=0;
	check(seed_dns(dev,&dns,&router,0)&&
		get(domain,interface,efi_ip6_config_dns_server,memory,0)==EFI_NOT_FOUND&&*size==0,
		"withdrawn DNS does not leak a different NIC's entry");
	check(!netdev_unregister(dev)&&!efi_providers_refresh(domain),"remove the NIC and refresh protocol discovery");
	selftest_wait_loop("unpublish Ip6Config on the detached NIC"){
		uintn_t detached=0;
		if(efi_protocol_lookup(domain,handle,&gEfiIp6ConfigProtocolGuid,&detached)!=EFI_SUCCESS)break;
		task_msleep(1);
	}
	check(get(domain,interface,efi_ip6_config_interface,memory,0)==EFI_INVALID_PARAMETER,
		"reject a stale interface after detachment");
done:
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
