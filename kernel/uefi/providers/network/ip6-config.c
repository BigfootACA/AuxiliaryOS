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

static bool ranges_overlap(uintn_t left,uintn_t left_size,uintn_t right,uintn_t right_size){
	if(!left_size||!right_size)return false;
	return left<=right?right-left<left_size:left-right<right_size;
}

static bool output_ranges(efi_domain*domain,const ip6_config_output*out){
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
	if(mm_copy_to_user(domain->mm,out->address,data,size)||
		mm_copy_to_user(domain->mm,out->size_address,&size,sizeof(size)))return EFI_INVALID_PARAMETER;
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

	uintn_t address_offset=sizeof(efi_ip6_config_interface_info);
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
	efi_ip6_config_interface_info*info=zalloc(size);
	if(!info){
		status=EFI_OUT_OF_RESOURCES;
		goto done;
	}
	for(size_t i=0;i<sizeof(nic->name)&&i+1<ARRAY_SIZE(info->name)&&nic->name[i];i++)
		info->name[i]=(uint8_t)nic->name[i];
	info->if_type=nic->mode.if_type;
	info->hw_address_size=ETH_ALEN;
	memcpy(info->hw_address.Addr,nic->mac,ETH_ALEN);
	info->address_info_count=view.address_count;
	info->route_count=view.route_count;
	efi_ip6_address_info*addresses=(void*)((uint8_t*)info+address_offset);
	efi_ip6_route_table*routes=(void*)((uint8_t*)info+route_offset);
	if(view.address_count)info->address_info=(void*)(out->address+address_offset);
	if(view.route_count)info->route_table=(void*)(out->address+route_offset);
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

efi_status efi_net_ip6_config(efi_domain*domain,efi_net_nic*nic,unsigned method,const uint64_t*args){
	switch(method){
		case EFI_NET_IP6_CONFIG_GET:return config_get(domain,nic,args);
		case EFI_NET_IP6_CONFIG_SET:
			return args[1]<efi_ip6_config_maximum?EFI_WRITE_PROTECTED:EFI_UNSUPPORTED;
		case EFI_NET_IP6_CONFIG_REGISTER:
			return args[2]?EFI_UNSUPPORTED:EFI_INVALID_PARAMETER;
		case EFI_NET_IP6_CONFIG_UNREGISTER:
			return args[2]?EFI_NOT_FOUND:EFI_INVALID_PARAMETER;
		default:return EFI_UNSUPPORTED;
	}
}
