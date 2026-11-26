// SPDX-License-Identifier: LGPL-3.0-or-later

#include"network-private.h"
#include<kernel/net/ipv6.h>

typedef struct ip6_config_output{
	uintn_t size_address,address,capacity;
}ip6_config_output;

typedef struct ip6_interface_lists{
	ipv6_address_info addresses[IPV6_ADDRESS_MAX];
	ipv6_route_info routes[IPV6_ADDRESS_MAX+IPV6_ROUTE_MAX];
}ip6_interface_lists;

typedef struct ip6_interface_abi32{
	char16 name[32];
	uint8_t if_type;
	uint32_t hw_address_size;
	efi_mac_address hw_address;
	uint32_t address_info_count;
	uint32_t address_info;
	uint32_t route_count;
	uint32_t route_table;
}ip6_interface_abi32;

typedef struct ip6_interface_abi64{
	char16 name[32];
	uint8_t if_type;
	uint32_t hw_address_size;
	efi_mac_address hw_address;
	uint32_t address_info_count;
	uint64_t address_info;
	uint32_t route_count;
	uint64_t route_table;
}ip6_interface_abi64;

typedef struct ip6_interface_layout{
	unsigned pointer_bytes;
	size_t header_size,address_info_count_offset,address_info_pointer_offset;
	size_t route_count_offset,route_table_pointer_offset;
}ip6_interface_layout;

static_assert(sizeof(ip6_interface_abi32)==120,"32-bit IPv6 interface ABI");
static_assert(sizeof(ip6_interface_abi64)==136,"64-bit IPv6 interface ABI");
static_assert(offsetof(ip6_interface_abi32,address_info)==108,"32-bit IPv6 address pointer");
static_assert(offsetof(ip6_interface_abi32,route_count)==112,"32-bit IPv6 route count");
static_assert(offsetof(ip6_interface_abi32,route_table)==116,"32-bit IPv6 route pointer");
static_assert(offsetof(ip6_interface_abi64,address_info)==112,"64-bit IPv6 address pointer");
static_assert(offsetof(ip6_interface_abi64,route_count)==120,"64-bit IPv6 route count");
static_assert(offsetof(ip6_interface_abi64,route_table)==128,"64-bit IPv6 route pointer");

static bool interface_layout(unsigned pointer_bytes,ip6_interface_layout*layout){
	if(pointer_bytes==4){
		*layout=(ip6_interface_layout){
			.pointer_bytes=4,.header_size=sizeof(ip6_interface_abi32),
			.address_info_count_offset=offsetof(ip6_interface_abi32,address_info_count),
			.address_info_pointer_offset=offsetof(ip6_interface_abi32,address_info),
			.route_count_offset=offsetof(ip6_interface_abi32,route_count),
			.route_table_pointer_offset=offsetof(ip6_interface_abi32,route_table),
		};
		return true;
	}
	if(pointer_bytes==8){
		*layout=(ip6_interface_layout){
			.pointer_bytes=8,.header_size=sizeof(ip6_interface_abi64),
			.address_info_count_offset=offsetof(ip6_interface_abi64,address_info_count),
			.address_info_pointer_offset=offsetof(ip6_interface_abi64,address_info),
			.route_count_offset=offsetof(ip6_interface_abi64,route_count),
			.route_table_pointer_offset=offsetof(ip6_interface_abi64,route_table),
		};
		return true;
	}
	return false;
}

static void store_u8(void*base,size_t offset,uint8_t value){
	memcpy((uint8_t*)base+offset,&value,sizeof(value));
}

static void store_u32(void*base,size_t offset,uint32_t value){
	memcpy((uint8_t*)base+offset,&value,sizeof(value));
}

static bool store_pointer(void*base,size_t offset,uintn_t value,unsigned bytes){
	if(bytes==4){
		if(value>UINT32_MAX)return false;
		uint32_t pointer=value;
		memcpy((uint8_t*)base+offset,&pointer,sizeof(pointer));
		return true;
	}
	if(bytes==8){
		uint64_t pointer=value;
		memcpy((uint8_t*)base+offset,&pointer,sizeof(pointer));
		return true;
	}
	return false;
}

#ifdef CONFIG_SELFTEST
static efi_ip6_config_copy_hook ip6_copy_hook;
static void*ip6_copy_hook_context;

void efi_net_ip6_config_set_test_copy_hook(efi_ip6_config_copy_hook hook,void*context){
	ip6_copy_hook=hook;
	ip6_copy_hook_context=context;
}

static void ip6_copy_notify(efi_ip6_config_copy_step step){
	if(ip6_copy_hook)ip6_copy_hook(ip6_copy_hook_context,step);
}
#else
static void ip6_copy_notify(efi_ip6_config_copy_step step){
	(void)step;
}
#endif

static bool ranges_overlap(uintn_t left,uintn_t left_size,uintn_t right,uintn_t right_size){
	if(!left_size||!right_size)return false;
	return left<=right?right-left<left_size:left-right<right_size;
}

static bool output_ranges(efi_domain*domain,const ip6_config_output*out){
	/* Data is ignored for a size query, even if the caller supplied a value. */
	if(!out->capacity)return true;
	return out->address&&
		!ranges_overlap(out->address,out->capacity,out->size_address,sizeof(uintn_t))&&
		efi_provider_user_range(domain->mm,out->address,out->capacity,VM_WRITE);
}

static efi_status output_check(efi_domain*domain,const ip6_config_output*out,uintn_t size){
	if(out->capacity<size){
		if(mm_copy_to_user(domain->mm,out->size_address,&size,sizeof(size)))return EFI_INVALID_PARAMETER;
		return EFI_BUFFER_TOO_SMALL;
	}
	return EFI_SUCCESS;
}

static efi_status output_copy(efi_domain*domain,const ip6_config_output*out,const void*data,uintn_t size){
	uintn_t previous=out->capacity;
	if(mm_copy_to_user(domain->mm,out->size_address,&size,sizeof(size)))return EFI_INVALID_PARAMETER;
	__atomic_thread_fence(__ATOMIC_RELEASE);
	ip6_copy_notify(EFI_IP6_CONFIG_COPY_SIZE);
	if(mm_copy_to_user(domain->mm,out->address,data,size)){
		(void)mm_copy_to_user(domain->mm,out->size_address,&previous,sizeof(previous));
		return EFI_INVALID_PARAMETER;
	}
	ip6_copy_notify(EFI_IP6_CONFIG_COPY_DATA);
	return EFI_SUCCESS;
}

static efi_status output_value(efi_domain*domain,const ip6_config_output*out,const void*data,uintn_t size){
	efi_status status=output_check(domain,out,size);
	if(status!=EFI_SUCCESS)return status;
	return output_copy(domain,out,data,size);
}

static efi_status read_view(efi_net_nic*nic,ipv6_interface_view*view){
	int r=ipv6_interface_read(nic->dev,view);
	if(r==ENODEV||(!r&&view->incarnation!=nic->incarnation))return EFI_NO_MEDIA;
	return efi_net_errno(r);
}

static uint64_t signature_start(efi_ip6_config_data_type type){
	return UINT64_C(0xcbf29ce484222325)^type;
}

static uint64_t signature_bytes(uint64_t hash,const void*data,size_t size){
	const uint8_t*bytes=data;
	for(size_t i=0;i<size;i++)hash=(hash^bytes[i])*UINT64_C(0x100000001b3);
	return hash;
}

static bool config_signature(efi_net_nic*nic,efi_ip6_config_data_type type,uint64_t*signature){
	uint64_t hash=signature_start(type);
	if(type==efi_ip6_config_interface){
		ip6_interface_lists*lists=malloc(sizeof(*lists));
		if(!lists)return false;
		ipv6_interface_view view={
			.addresses=lists->addresses,.address_capacity=ARRAY_SIZE(lists->addresses),
			.routes=lists->routes,.route_capacity=ARRAY_SIZE(lists->routes),
		};
		efi_status status=read_view(nic,&view);
		if(status!=EFI_SUCCESS){
			free(lists);
			return false;
		}
		hash=signature_bytes(hash,nic->name,sizeof(nic->name));
		hash=signature_bytes(hash,&nic->mode.if_type,sizeof(nic->mode.if_type));
		hash=signature_bytes(hash,nic->mac,sizeof(nic->mac));
		hash=signature_bytes(hash,&view.address_count,sizeof(view.address_count));
		for(size_t i=0;i<view.address_count&&i<view.address_capacity;i++){
			hash=signature_bytes(hash,&lists->addresses[i].address,sizeof(lists->addresses[i].address));
			hash=signature_bytes(hash,&lists->addresses[i].prefix_length,sizeof(lists->addresses[i].prefix_length));
		}
		hash=signature_bytes(hash,&view.route_count,sizeof(view.route_count));
		for(size_t i=0;i<view.route_count&&i<view.route_capacity;i++){
			hash=signature_bytes(hash,&lists->routes[i].gateway,sizeof(lists->routes[i].gateway));
			hash=signature_bytes(hash,&lists->routes[i].destination,sizeof(lists->routes[i].destination));
			hash=signature_bytes(hash,&lists->routes[i].prefix_length,sizeof(lists->routes[i].prefix_length));
		}
		free(lists);
		*signature=hash;
		return true;
	}
	if(type==efi_ip6_config_dns_server){
		struct in6_addr servers[IPV6_DNS_MAX];
		ipv6_interface_view view={.dns=servers,.dns_capacity=ARRAY_SIZE(servers)};
		if(read_view(nic,&view)!=EFI_SUCCESS)return false;
		hash=signature_bytes(hash,&view.dns_count,sizeof(view.dns_count));
		for(size_t i=0;i<view.dns_count&&i<view.dns_capacity;i++)
			hash=signature_bytes(hash,&servers[i],sizeof(servers[i]));
		*signature=hash;
		return true;
	}
	if(type==efi_ip6_config_policy||type==efi_ip6_config_dup_addr_detect_transmits){
		ipv6_interface_view view={0};
		if(read_view(nic,&view)!=EFI_SUCCESS)return false;
		if(type==efi_ip6_config_policy)hash=signature_bytes(hash,&view.automatic,sizeof(view.automatic));
		else hash=signature_bytes(hash,&view.dad_transmits,sizeof(view.dad_transmits));
		*signature=hash;
		return true;
	}
	*signature=hash;
	return true;
}

static void config_signal(efi_domain*domain,efi_net_nic*nic,efi_ip6_config_data_type type){
	for(list*l=list_first(nic->ip6_notify[type]);l;l=list_next(l)){
		container_val(notify,l,efi_net_ip6_notify,node);
		if(notify->event)(void)efi_event_signal_pin(domain,notify->event);
	}
}

void efi_net_ip6_config_refresh(efi_domain*domain,efi_net_nic*nic){
	for(unsigned type=0;type<efi_ip6_config_maximum;type++){
		if(!nic->ip6_notify[type])continue;
		uint64_t signature;
		if(!config_signature(nic,type,&signature))continue;
		if(!nic->ip6_signature_valid[type]){
			nic->ip6_signature[type]=signature;
			nic->ip6_signature_valid[type]=true;
			continue;
		}
		if(nic->ip6_signature[type]==signature)continue;
		nic->ip6_signature[type]=signature;
		config_signal(domain,nic,type);
	}
}

static efi_status interface_info(efi_domain*domain,efi_net_nic*nic,const ip6_config_output*out){
	ip6_interface_lists*lists=malloc(sizeof(*lists));
	if(!lists)return EFI_OUT_OF_RESOURCES;
	ipv6_interface_view view={
		.addresses=lists->addresses,.address_capacity=ARRAY_SIZE(lists->addresses),
		.routes=lists->routes,.route_capacity=ARRAY_SIZE(lists->routes),
	};
	efi_status status=read_view(nic,&view);
	if(status!=EFI_SUCCESS)goto done;
	if(view.address_count>view.address_capacity||view.route_count>view.route_capacity){
		status=EFI_DEVICE_ERROR;
		goto done;
	}

	ip6_interface_layout layout;
	if(!interface_layout(domain->abi_pointer_bytes,&layout)){
		status=EFI_DEVICE_ERROR;
		goto done;
	}
	uintn_t address_offset=layout.header_size;
	uintn_t address_size,route_offset,route_size,size;
	if(__builtin_mul_overflow((uintn_t)view.address_count,
		sizeof(efi_ip6_address_info),&address_size)||
		__builtin_mul_overflow((uintn_t)view.route_count,
		sizeof(efi_ip6_route_table),&route_size)||
		__builtin_add_overflow(address_offset,address_size,&route_offset)||
		__builtin_add_overflow(route_offset,route_size,&size)){
		status=EFI_DEVICE_ERROR;
		goto done;
	}
	status=output_check(domain,out,size);
	if(status!=EFI_SUCCESS)goto done;
	uint8_t*info=zalloc(size);
	if(!info){
		status=EFI_OUT_OF_RESOURCES;
		goto done;
	}
	char16 name[32]={0};
	for(size_t i=0;i<sizeof(nic->name)&&i+1<ARRAY_SIZE(name)&&nic->name[i];i++)
		name[i]=(char16)(uint8_t)nic->name[i];
	memcpy(info,name,sizeof(name));
	store_u8(info,offsetof(ip6_interface_abi32,if_type),nic->mode.if_type);
	store_u32(info,offsetof(ip6_interface_abi32,hw_address_size),ETH_ALEN);
	memcpy(info+offsetof(ip6_interface_abi32,hw_address),nic->mac,ETH_ALEN);
	store_u32(info,layout.address_info_count_offset,view.address_count);
	store_u32(info,layout.route_count_offset,view.route_count);
	efi_ip6_address_info*addresses=(void*)((uint8_t*)info+address_offset);
	efi_ip6_route_table*routes=(void*)((uint8_t*)info+route_offset);
	if(!store_pointer(info,layout.address_info_pointer_offset,
		view.address_count?out->address+address_offset:0,layout.pointer_bytes)||
		!store_pointer(info,layout.route_table_pointer_offset,
		view.route_count?out->address+route_offset:0,layout.pointer_bytes)){
		free(info);
		status=EFI_DEVICE_ERROR;
		goto done;
	}
	for(size_t i=0;i<view.address_count;i++){
		memcpy(addresses[i].address.Addr,&lists->addresses[i].address,sizeof(efi_ipv6_address));
		addresses[i].prefix_length=lists->addresses[i].prefix_length;
	}
	for(size_t i=0;i<view.route_count;i++){
		memcpy(routes[i].gateway.Addr,&lists->routes[i].gateway,sizeof(efi_ipv6_address));
		memcpy(routes[i].destination.Addr,&lists->routes[i].destination,sizeof(efi_ipv6_address));
		routes[i].prefix_length=lists->routes[i].prefix_length;
	}
	status=output_copy(domain,out,info,size);
	free(info);
done:
	free(lists);
	return status;
}

static efi_status config_get(efi_domain*domain,efi_net_nic*nic,const uint64_t*args){
	if(args[2]>UINTN_MAX||args[3]>UINTN_MAX)return EFI_INVALID_PARAMETER;
	ip6_config_output out={.size_address=(uintn_t)args[2],.address=(uintn_t)args[3]};
	if(!efi_provider_user_range(domain->mm,out.size_address,sizeof(out.capacity),VM_READ|VM_WRITE)||
		mm_copy_from_user(domain->mm,&out.capacity,out.size_address,sizeof(out.capacity))||
		!output_ranges(domain,&out))return EFI_INVALID_PARAMETER;
	if(!out.capacity)out.address=0;
	if(args[1]==efi_ip6_config_interface)return interface_info(domain,nic,&out);
	struct in6_addr servers[IPV6_DNS_MAX];
	ipv6_interface_view view={0};
	if(args[1]==efi_ip6_config_dns_server){
		view.dns=servers;
		view.dns_capacity=ARRAY_SIZE(servers);
	}
	efi_status status=read_view(nic,&view);
	if(status!=EFI_SUCCESS)return status;
	switch(args[1]){
		case efi_ip6_config_policy:{
			efi_ip6_config_policy_value policy=view.automatic?efi_ip6_config_automatic:efi_ip6_config_manual;
			return output_value(domain,&out,&policy,sizeof(policy));
		}
		case efi_ip6_config_dup_addr_detect_transmits:{
			uint32_t transmits=view.dad_transmits;
			return output_value(domain,&out,&transmits,sizeof(transmits));
		}
		case efi_ip6_config_dns_server:
			if(view.dns_count>view.dns_capacity)return EFI_DEVICE_ERROR;
			if(view.dns_count)return output_value(domain,&out,servers,view.dns_count*sizeof(servers[0]));
			return EFI_NOT_FOUND;
		default:return EFI_NOT_FOUND;
	}
}

static efi_status config_register(efi_domain*domain,efi_net_nic*nic,const uint64_t*args){
	if(!args[2]||args[2]>UINTN_MAX)return EFI_INVALID_PARAMETER;
	if(args[1]>=efi_ip6_config_maximum)return EFI_UNSUPPORTED;
	list*head=nic->ip6_notify[args[1]];
	for(list*l=list_first(head);l;l=list_next(l)){
		container_val(notify,l,efi_net_ip6_notify,node);
		if(notify->handle==args[2])return EFI_ACCESS_DENIED;
	}
	efi_net_ip6_notify*notify=zalloc(sizeof(*notify));
	if(!notify)return EFI_OUT_OF_RESOURCES;
	efi_status status=efi_event_pin(domain,args[2],&notify->event);
	if(status!=EFI_SUCCESS){
		free(notify);
		return status;
	}
	notify->handle=args[2];
	list_obj_add(&nic->ip6_notify[args[1]],&notify->node);
	nic->ip6_signature_valid[args[1]]=config_signature(nic,args[1],&nic->ip6_signature[args[1]]);
	__atomic_add_fetch(&nic->state->ip6_notify_count,1,__ATOMIC_RELEASE);
	efi_net_wake(nic->state);
	return EFI_SUCCESS;
}

static efi_status config_unregister(efi_domain*domain,efi_net_nic*nic,const uint64_t*args){
	if(!args[2]||args[2]>UINTN_MAX)return EFI_INVALID_PARAMETER;
	if(args[1]>=efi_ip6_config_maximum)return EFI_NOT_FOUND;
	list*head=nic->ip6_notify[args[1]];
	for(list*l=list_first(head);l;l=list_next(l)){
		container_val(notify,l,efi_net_ip6_notify,node);
		if(notify->handle!=args[2])continue;
		list_obj_strip(&nic->ip6_notify[args[1]],&notify->node);
		efi_event_release(domain,notify->event);
		free(notify);
		if(nic->state->ip6_notify_count)
			__atomic_sub_fetch(&nic->state->ip6_notify_count,1,__ATOMIC_RELEASE);
		return EFI_SUCCESS;
	}
	return EFI_NOT_FOUND;
}

efi_status efi_net_ip6_config(efi_domain*domain,efi_net_nic*nic,unsigned method,const uint64_t*args){
	switch(method){
		case EFI_NET_IP6_CONFIG_GET:return config_get(domain,nic,args);
		case EFI_NET_IP6_CONFIG_SET:
			return args[1]<efi_ip6_config_maximum?EFI_WRITE_PROTECTED:EFI_UNSUPPORTED;
		case EFI_NET_IP6_CONFIG_REGISTER:
			return config_register(domain,nic,args);
		case EFI_NET_IP6_CONFIG_UNREGISTER:
			return config_unregister(domain,nic,args);
		default:return EFI_UNSUPPORTED;
	}
}
