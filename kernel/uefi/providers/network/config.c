/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"network-private.h"
#include<net/route.h>
#include<netinet/in.h>
#include<efi/efi_spec.h>

static efi_status config_get_size(efi_domain*domain,uintn_t address,uintn_t*size){
	if(!address||!efi_provider_user_range(domain->mm,address,sizeof(*size),VM_READ|VM_WRITE))
		return EFI_INVALID_PARAMETER;
	if(mm_copy_from_user(domain->mm,size,address,sizeof(*size)))return EFI_INVALID_PARAMETER;
	return EFI_SUCCESS;
}

static efi_status config_put_size(efi_domain*domain,uintn_t address,uintn_t size){
	if(mm_copy_to_user(domain->mm,address,&size,sizeof(size)))return EFI_INVALID_PARAMETER;
	return EFI_SUCCESS;
}

static efi_status config_small(efi_domain*domain,uintn_t address,uintn_t size){
	if(mm_copy_to_user(domain->mm,address,&size,sizeof(size)))return EFI_INVALID_PARAMETER;
	return EFI_BUFFER_TOO_SMALL;
}

static efi_status config_copy(efi_domain*domain,uintn_t address,const void*data,size_t size){
	if(mm_copy_to_user(domain->mm,address,data,size))return EFI_INVALID_PARAMETER;
	return EFI_SUCCESS;
}

static efi_status config_read(efi_domain*domain,void*data,uintn_t address,size_t size){
	if(!address||!efi_provider_user_range(domain->mm,address,size,VM_READ))
		return EFI_INVALID_PARAMETER;
	if(mm_copy_from_user(domain->mm,data,address,size))return EFI_INVALID_PARAMETER;
	return EFI_SUCCESS;
}

static bool config_ipv4_unicast(efi_net_nic*nic,uint32_t address){
	uint32_t host=ntohl(address);
	if(!host||host==UINT32_MAX||(host>>28)==0xe)return false;
	if(!nic->manual_count||!nic->manual_netmask[0])return true;
	uint32_t mask=ntohl(nic->manual_netmask[0]);
	uint32_t local=ntohl(nic->manual_address[0]);
	if((host&mask)!=(local&mask))return false;
	uint32_t prefix=0,value=mask;
	while(value&0x80000000U){
		prefix++;
		value<<=1;
	}
	if(prefix<31&&(!(host&~mask)||(host&~mask)==~mask))return false;
	return true;
}

static void config_interface(efi_net_nic*nic,efi_ip4_config2_interface_info*info){
	ipv4_address_info address;
	memzero(info,sizeof(*info));
	for(size_t i=0;i<sizeof(nic->name)&&nic->name[i];i++)info->name[i]=(char16)nic->name[i];
	info->if_type=1;
	info->hw_address_size=ETH_ALEN;
	memcpy(info->hw_address.Addr,nic->mac,ETH_ALEN);
	if(ipv4_address_get(nic->dev,&address)==0){
		memcpy(info->station_address.Addr,&address.address,sizeof(address.address));
		memcpy(info->subnet_mask.Addr,&address.netmask,sizeof(address.netmask));
	}
}

static efi_status config_get_interface(efi_domain*domain,efi_net_nic*nic,uintn_t size_address,uintn_t data){
	efi_ip4_config2_interface_info info;
	uintn_t size=0;
	efi_status status=config_get_size(domain,size_address,&size);
	if(status!=EFI_SUCCESS)return status;
	config_interface(nic,&info);
	size_t count=0,total=0,capacity=0;
	status=efi_net_route_snapshot(nic,NULL,0,NULL,&capacity);
	if(status!=EFI_SUCCESS&&status!=EFI_BUFFER_TOO_SMALL)return status;
	uintn_t required=sizeof(info)+capacity*sizeof(efi_ip4_route_table);
	if(!data||size<required)return config_small(domain,size_address,required);
	efi_ip4_route_table*routes=capacity?malloc(capacity*sizeof(*routes)):NULL;
	if(capacity&&!routes)return EFI_OUT_OF_RESOURCES;
	status=efi_net_route_snapshot(nic,routes,capacity,&count,&total);
	if(status==EFI_BUFFER_TOO_SMALL){
		status=config_small(domain,size_address,sizeof(info)+total*sizeof(*routes));
		goto out;
	}
	if(status!=EFI_SUCCESS)goto out;
	required=sizeof(info)+count*sizeof(*routes);
	info.route_table_size=(uint32_t)(count*sizeof(*routes));
	info.route_table=count?(void*)(data+sizeof(info)):NULL;
	if((status=config_copy(domain,data,&info,sizeof(info)))!=EFI_SUCCESS)goto out;
	if(count&&(status=config_copy(domain,data+sizeof(info),routes,count*sizeof(*routes)))!=EFI_SUCCESS)
		goto out;
out:
	free(routes);
	if(status!=EFI_SUCCESS)return status;
	return config_put_size(domain,size_address,required);
}

static efi_status config_get_policy(efi_domain*domain,efi_net_nic*nic,uintn_t size_address,uintn_t data){
	uintn_t size=0;
	efi_status status=config_get_size(domain,size_address,&size);
	if(status!=EFI_SUCCESS)return status;
	if(!data||size<sizeof(uint32_t))
		return config_small(domain,size_address,sizeof(uint32_t));
	uint32_t policy=nic->policy;
	if((status=config_copy(domain,data,&policy,sizeof(policy)))!=EFI_SUCCESS)return status;
	return config_put_size(domain,size_address,sizeof(policy));
}

static efi_status config_get_manual(efi_domain*domain,efi_net_nic*nic,uintn_t size_address,uintn_t data){
	uintn_t size=0;
	efi_status status=config_get_size(domain,size_address,&size);
	if(status!=EFI_SUCCESS)return status;
	size_t required=nic->manual_count*sizeof(efi_ip4_config2_manual_address);
	if(!data||size<required)return config_small(domain,size_address,required);
	for(size_t i=0;i<nic->manual_count;i++){
		efi_ip4_config2_manual_address entry;
		memcpy(entry.address.Addr,&nic->manual_address[i],sizeof(uint32_t));
		memcpy(entry.subnet_mask.Addr,&nic->manual_netmask[i],sizeof(uint32_t));
		if((status=config_copy(domain,data+i*sizeof(entry),&entry,sizeof(entry)))!=EFI_SUCCESS)
			return status;
	}
	return config_put_size(domain,size_address,required);
}

static efi_status config_get_gateway(efi_domain*domain,efi_net_nic*nic,uintn_t size_address,uintn_t data){
	uintn_t size=0;
	efi_status status=config_get_size(domain,size_address,&size);
	if(status!=EFI_SUCCESS)return status;
	size_t required=nic->gateway_count*sizeof(efi_ip4_route_table);
	if(!data||size<required)return config_small(domain,size_address,required);
	if(required&&(status=config_copy(domain,data,nic->gateway,required))!=EFI_SUCCESS)return status;
	return config_put_size(domain,size_address,required);
}

static efi_status config_get_dns(efi_domain*domain,efi_net_nic*nic,uintn_t size_address,uintn_t data){
	uintn_t size=0;
	efi_status status=config_get_size(domain,size_address,&size);
	if(status!=EFI_SUCCESS)return status;
	size_t required=nic->dns_count*sizeof(efi_ipv4_address);
	if(!nic->dns_count){
		(void)config_put_size(domain,size_address,0);
		return EFI_NOT_FOUND;
	}
	if(!data||size<required)return config_small(domain,size_address,required);
	if((status=config_copy(domain,data,nic->dns,required))!=EFI_SUCCESS)return status;
	return config_put_size(domain,size_address,required);
}

static void config_notify(efi_domain*domain,efi_net_nic*nic,efi_ip4_config2_data_type type){
	if(type>=efi_ip4_config2_data_type_maximum)return;
	efi_net_notify*notify=&nic->notify[type];
	if(notify->active&&notify->event)(void)efi_event_signal_pin(domain,notify->event);
}

static efi_status config_set_policy(efi_domain*domain,efi_net_nic*nic,const uint64_t*args){
	if(args[2]!=sizeof(uint32_t))return EFI_BAD_BUFFER_SIZE;
	uint32_t policy=0;
	if(!efi_provider_user_range(domain->mm,args[3],sizeof(policy),VM_READ))
		return EFI_INVALID_PARAMETER;
	if(mm_copy_from_user(domain->mm,&policy,args[3],sizeof(policy)))return EFI_INVALID_PARAMETER;
	if(policy>=efi_ip4_config2_policy_max)return EFI_INVALID_PARAMETER;
	if(policy!=efi_ip4_config2_policy_static)return EFI_UNSUPPORTED;
	nic->policy=policy;
	config_notify(domain,nic,efi_ip4_config2_data_type_policy);
	return EFI_SUCCESS;
}

static void config_manual_release(efi_net_nic*nic,uint32_t*address,size_t count){
	for(size_t i=0;i<count;i++)if(address[i])
		(void)ipv4_address_delete_owned(nic->dev,address[i],nic->backing);
}

static efi_status config_set_manual(efi_domain*domain,efi_net_nic*nic,const uint64_t*args){
	if(args[2]%sizeof(efi_ip4_config2_manual_address))return EFI_BAD_BUFFER_SIZE;
	size_t count=args[2]/sizeof(efi_ip4_config2_manual_address);
	if(count>IPV4_ADDRESS_MAX)return EFI_OUT_OF_RESOURCES;
	efi_ip4_config2_manual_address input[IPV4_ADDRESS_MAX];
	if(count&&config_read(domain,input,args[3],args[2])!=EFI_SUCCESS)return EFI_INVALID_PARAMETER;
	uint32_t old_address[IPV4_ADDRESS_MAX],old_netmask[IPV4_ADDRESS_MAX];
	size_t old_count=nic->manual_count;
	memcpy(old_address,nic->manual_address,sizeof(old_address));
	memcpy(old_netmask,nic->manual_netmask,sizeof(old_netmask));
	config_manual_release(nic,old_address,old_count);
	for(size_t i=0;i<count;i++){
		uint32_t address=0,netmask=0;
		memcpy(&address,input[i].address.Addr,sizeof(address));
		memcpy(&netmask,input[i].subnet_mask.Addr,sizeof(netmask));
		int r=ipv4_address_claim(nic->dev,address,netmask,0,nic->backing);
		if(r){
			config_manual_release(nic,nic->manual_address,i);
			nic->manual_count=0;
			for(size_t j=0;j<old_count;j++)
				(void)ipv4_address_claim(nic->dev,old_address[j],old_netmask[j],0,nic->backing);
			nic->manual_count=old_count;
			memcpy(nic->manual_address,old_address,sizeof(old_address));
			memcpy(nic->manual_netmask,old_netmask,sizeof(old_netmask));
			return efi_net_errno(r);
		}
		nic->manual_address[i]=address;
		nic->manual_netmask[i]=netmask;
		nic->manual_count=i+1;
	}
	nic->manual_count=count;
	config_notify(domain,nic,efi_ip4_config2_data_type_manual_address);
	return EFI_SUCCESS;
}

static efi_status config_set_gateway(efi_domain*domain,efi_net_nic*nic,const uint64_t*args){
	if(args[2]%sizeof(efi_ipv4_address))return EFI_BAD_BUFFER_SIZE;
	size_t count=args[2]/sizeof(efi_ipv4_address);
	if(count>IPV4_ROUTE_MAX)return EFI_OUT_OF_RESOURCES;
	efi_ipv4_address input[IPV4_ROUTE_MAX];
	if(count&&config_read(domain,input,args[3],args[2])!=EFI_SUCCESS)return EFI_INVALID_PARAMETER;
	for(size_t i=0;i<count;i++){
		uint32_t gateway;
		memcpy(&gateway,input[i].Addr,sizeof(gateway));
		if(!config_ipv4_unicast(nic,gateway))return EFI_INVALID_PARAMETER;
		for(size_t j=0;j<i;j++)
			if(!memcmp(input[i].Addr,input[j].Addr,sizeof(gateway)))
				return EFI_INVALID_PARAMETER;
	}
	uint32_t added[IPV4_ROUTE_MAX],removed[IPV4_ROUTE_MAX];
	size_t added_count=0,removed_count=0;
	efi_status failure=EFI_DEVICE_ERROR;
	for(size_t i=0;i<count;i++){
		uint32_t gateway=0;
		memcpy(&gateway,input[i].Addr,sizeof(gateway));
		bool existing=false;
		for(size_t j=0;j<nic->gateway_count;j++){
			uint32_t old=0;
			memcpy(&old,nic->gateway[j].gateway_address.Addr,sizeof(old));
			if(old==gateway){
				existing=true;
				break;
			}
		}
		if(existing)continue;
		ipv4_route_info route={
			.ifindex=nic->ifindex,
			.destination=0,
			.netmask=0,
			.gateway=gateway,
			.flags=RTF_UP|RTF_GATEWAY,
		};
		int r=ipv4_route_add_owned(&route,nic->backing);
		if(r){
			failure=efi_net_errno(r);
			goto rollback_added;
		}
		added[added_count++]=gateway;
	}
	for(size_t i=0;i<nic->gateway_count;i++){
		uint32_t gateway=0;
		memcpy(&gateway,nic->gateway[i].gateway_address.Addr,sizeof(gateway));
		bool retained=false;
		for(size_t j=0;j<count;j++)
			if(!memcmp(input[j].Addr,&gateway,sizeof(gateway))){
				retained=true;
				break;
			}
		if(retained)continue;
		ipv4_route_info route={
			.ifindex=nic->ifindex,
			.destination=0,
			.netmask=0,
			.gateway=gateway,
			.flags=RTF_UP|RTF_GATEWAY,
		};
		int r=ipv4_route_delete_owned(&route,nic->backing);
		if(r){
			failure=efi_net_errno(r);
			goto rollback_removed;
		}
		removed[removed_count++]=gateway;
	}
	nic->gateway_count=0;
	for(size_t i=0;i<count;i++)
		nic->gateway[nic->gateway_count++]=(efi_ip4_route_table){
			.gateway_address=input[i],
		};
	config_notify(domain,nic,efi_ip4_config2_data_type_gateway);
	return EFI_SUCCESS;
rollback_removed:
	for(size_t i=0;i<removed_count;i++){
		ipv4_route_info route={
			.ifindex=nic->ifindex,
			.destination=0,
			.netmask=0,
			.gateway=removed[i],
			.flags=RTF_UP|RTF_GATEWAY,
		};
		(void)ipv4_route_add_owned(&route,nic->backing);
	}
rollback_added:
	for(size_t i=0;i<added_count;i++){
		ipv4_route_info route={
			.ifindex=nic->ifindex,
			.destination=0,
			.netmask=0,
			.gateway=added[i],
			.flags=RTF_UP|RTF_GATEWAY,
		};
		(void)ipv4_route_delete_owned(&route,nic->backing);
	}
	return failure;
}

static efi_status config_set_dns(efi_domain*domain,efi_net_nic*nic,const uint64_t*args){
	if(!args[2]||args[2]%sizeof(efi_ipv4_address)||
		args[2]/sizeof(efi_ipv4_address)>EFI_NET_DNS_MAX)
		return EFI_BAD_BUFFER_SIZE;
	size_t count=args[2]/sizeof(efi_ipv4_address);
	efi_ipv4_address input[EFI_NET_DNS_MAX];
	if(config_read(domain,input,args[3],args[2])!=EFI_SUCCESS)
		return EFI_INVALID_PARAMETER;
	for(size_t i=0;i<count;i++){
		uint32_t address;
		memcpy(&address,input[i].Addr,sizeof(address));
		if(!config_ipv4_unicast(nic,address))return EFI_INVALID_PARAMETER;
		for(size_t j=0;j<i;j++)
			if(!memcmp(input[i].Addr,input[j].Addr,sizeof(address)))
				return EFI_INVALID_PARAMETER;
	}
	memcpy(nic->dns,input,count*sizeof(*input));
	nic->dns_count=count;
	config_notify(domain,nic,efi_ip4_config2_data_type_dns_server);
	return EFI_SUCCESS;
}

static efi_status config_set(efi_domain*domain,efi_net_nic*nic,const uint64_t*args){
	if(!efi_net_capable(nic->state,NS_CAP_NET_ADMIN))return EFI_ACCESS_DENIED;
	if(args[1]>=efi_ip4_config2_data_type_maximum)return EFI_NOT_FOUND;
	switch(args[1]){
		case efi_ip4_config2_data_type_interface_info:return EFI_UNSUPPORTED;
		case efi_ip4_config2_data_type_policy:return config_set_policy(domain,nic,args);
		case efi_ip4_config2_data_type_manual_address:return config_set_manual(domain,nic,args);
		case efi_ip4_config2_data_type_gateway:return config_set_gateway(domain,nic,args);
		case efi_ip4_config2_data_type_dns_server:return config_set_dns(domain,nic,args);
		default:return EFI_NOT_FOUND;
	}
}

static efi_status config_get(efi_domain*domain,efi_net_nic*nic,const uint64_t*args){
	if(args[1]>=efi_ip4_config2_data_type_maximum)return EFI_NOT_FOUND;
	switch(args[1]){
		case efi_ip4_config2_data_type_interface_info:
			return config_get_interface(domain,nic,args[2],args[3]);
		case efi_ip4_config2_data_type_policy:return config_get_policy(domain,nic,args[2],args[3]);
		case efi_ip4_config2_data_type_manual_address:return config_get_manual(domain,nic,args[2],args[3]);
		case efi_ip4_config2_data_type_gateway:return config_get_gateway(domain,nic,args[2],args[3]);
		case efi_ip4_config2_data_type_dns_server:return config_get_dns(domain,nic,args[2],args[3]);
		default:return EFI_NOT_FOUND;
	}
}

static efi_status config_register(efi_domain*domain,efi_net_nic*nic,const uint64_t*args){
	if(args[1]>=efi_ip4_config2_data_type_maximum)return EFI_INVALID_PARAMETER;
	efi_net_notify*notify=&nic->notify[args[1]];
	if(notify->active)return notify->handle==args[2]?EFI_ALREADY_STARTED:EFI_ACCESS_DENIED;
	efi_domain_event*event=NULL;
	efi_status status=efi_event_pin(domain,args[2],&event);
	if(status!=EFI_SUCCESS)return status;
	notify->event=event;
	notify->handle=args[2];
	notify->active=true;
	return EFI_SUCCESS;
}

static efi_status config_unregister(efi_domain*domain,efi_net_nic*nic,const uint64_t*args){
	if(args[1]>=efi_ip4_config2_data_type_maximum)return EFI_INVALID_PARAMETER;
	efi_net_notify*notify=&nic->notify[args[1]];
	if(!notify->active||notify->handle!=args[2])return EFI_NOT_FOUND;
	efi_event_release(domain,notify->event);
	memzero(notify,sizeof(*notify));
	return EFI_SUCCESS;
}

efi_status efi_net_config(efi_domain*domain,efi_net_nic*nic,unsigned method,const uint64_t*args){
	if(args[0]!=nic->config_interface)return EFI_INVALID_PARAMETER;
	switch(method){
		case EFI_NET_CONFIG_SET_DATA:return config_set(domain,nic,args);
		case EFI_NET_CONFIG_GET_DATA:return config_get(domain,nic,args);
		case EFI_NET_CONFIG_REGISTER_NOTIFY:return config_register(domain,nic,args);
		case EFI_NET_CONFIG_UNREGISTER_NOTIFY:return config_unregister(domain,nic,args);
		default:return EFI_UNSUPPORTED;
	}
}

static efi_status adapter_get_information(efi_domain*domain,efi_net_nic*nic,const uint64_t*args){
	efi_guid type;
	if(!args[1]||!args[2]||!args[3])return EFI_INVALID_PARAMETER;
	if(!efi_provider_user_range(domain->mm,args[1],sizeof(type),VM_READ))
		return EFI_INVALID_PARAMETER;
	if(mm_copy_from_user(domain->mm,&type,args[1],sizeof(type)))return EFI_INVALID_PARAMETER;
	if(!efi_provider_user_range(domain->mm,args[2],sizeof(uintn_t),VM_WRITE)||
		!efi_provider_user_range(domain->mm,args[3],sizeof(uintn_t),VM_READ|VM_WRITE))
		return EFI_INVALID_PARAMETER;
	size_t required=0;
	void*value=NULL;
	efi_adapter_info_media_state state={.media_state=EFI_NO_MEDIA};
	efi_adapter_info_media_type media={.media_type=nic->wireless?2:1};
	net_device_info netdev;
	if(!netdev_get_info(nic->dev,&netdev)&&
		has_bit(netdev.flags,NETDEV_F_RUNNING))state.media_state=EFI_SUCCESS;
	if(efi_guid_equals(&type,&gEfiAdapterInfoMediaStateGuid)){
		value=&state;required=sizeof(state);
	}else if(efi_guid_equals(&type,&gEfiAdapterInfoMediaTypeGuid)){
		value=&media;required=sizeof(media);
	}else return EFI_UNSUPPORTED;
	uintn_t allocated=0;
	efi_status status=efi_domain_allocate_pool(domain,efi_bs_data,required,&allocated);
	if(status!=EFI_SUCCESS)return status;
	memcpy((void*)mm_phys_to_virt(allocated),value,required);
	if(mm_copy_to_user(domain->mm,args[2],&allocated,sizeof(allocated))||
		mm_copy_to_user(domain->mm,args[3],&required,sizeof(required))){
		(void)efi_domain_free_pool(domain,allocated);
		return EFI_INVALID_PARAMETER;
	}
	return EFI_SUCCESS;
}

static efi_status adapter_supported(efi_domain*domain,const uint64_t*args){
	if(!args[1]||!args[2])return EFI_INVALID_PARAMETER;
	if(!efi_provider_user_range(domain->mm,args[1],sizeof(uintn_t),VM_WRITE)||
		!efi_provider_user_range(domain->mm,args[2],sizeof(uintn_t),VM_READ|VM_WRITE))
		return EFI_INVALID_PARAMETER;
	const efi_guid types[2]={gEfiAdapterInfoMediaStateGuid,gEfiAdapterInfoMediaTypeGuid};
	const uintn_t required=sizeof(types);
	uintn_t allocated=0;
	efi_status status=efi_domain_allocate_pool(domain,efi_bs_data,required,&allocated);
	if(status!=EFI_SUCCESS)return status;
	memcpy((void*)mm_phys_to_virt(allocated),types,required);
	uintn_t count=ARRAY_SIZE(types);
	if(mm_copy_to_user(domain->mm,args[1],&allocated,sizeof(allocated))||
		mm_copy_to_user(domain->mm,args[2],&count,sizeof(count))){
		(void)efi_domain_free_pool(domain,allocated);
		return EFI_INVALID_PARAMETER;
	}
	return EFI_SUCCESS;
}

efi_status efi_net_adapter(efi_domain*domain,efi_net_nic*nic,unsigned method,const uint64_t*args){
	if(args[0]!=nic->adapter_interface)return EFI_INVALID_PARAMETER;
	switch(method){
		case EFI_NET_ADAPTER_GET_INFORMATION:return adapter_get_information(domain,nic,args);
		case EFI_NET_ADAPTER_SET_INFORMATION:return EFI_UNSUPPORTED;
		case EFI_NET_ADAPTER_GET_SUPPORTED_TYPES:return adapter_supported(domain,args);
		default:return EFI_UNSUPPORTED;
	}
}
