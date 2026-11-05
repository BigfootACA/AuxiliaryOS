/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"network-private.h"
#include<netinet/in.h>
#include<netinet/ip.h>

static uint32_t ip4_address(const efi_ipv4_address*address){
	uint32_t value;
	memcpy(&value,address->Addr,sizeof(value));
	return value;
}

static efi_status ip4_read(efi_domain*domain,void*data,uintn_t address,size_t size){
	if(!address||!efi_provider_user_range(domain->mm,address,size,VM_READ))
		return EFI_INVALID_PARAMETER;
	if(mm_copy_from_user(domain->mm,data,address,size))return EFI_INVALID_PARAMETER;
	return EFI_SUCCESS;
}

static efi_status ip4_write(efi_domain*domain,uintn_t address,const void*data,size_t size){
	if(!address||!efi_provider_user_range(domain->mm,address,size,VM_WRITE))
		return EFI_INVALID_PARAMETER;
	if(mm_copy_to_user(domain->mm,address,data,size))return EFI_INVALID_PARAMETER;
	return EFI_SUCCESS;
}

static efi_status ip4_copy_fragments(
	efi_domain*domain,uintn_t table,uint32_t count,size_t total,void*buffer
){
	if(!count||count>EFI_NET_FRAGMENT_MAX||total>EFI_NET_IO_MAX)
		return EFI_INVALID_PARAMETER;
	size_t offset=0;
	for(uint32_t i=0;i<count;i++){
		efi_ip4_fragment_data fragment;
		uintn_t entry=table+i*sizeof(fragment);
		efi_status status=ip4_read(domain,&fragment,entry,sizeof(fragment));
		if(status!=EFI_SUCCESS)return status;
		if(fragment.fragment_length>total-offset)return EFI_INVALID_PARAMETER;
		status=ip4_read(domain,(uint8_t*)buffer+offset,(uintn_t)fragment.fragment_buffer,
			fragment.fragment_length);
		if(status!=EFI_SUCCESS)return status;
		offset+=fragment.fragment_length;
	}
	return offset==total?EFI_SUCCESS:EFI_INVALID_PARAMETER;
}

static void ip4_close_socket(efi_net_child*child){
	if(child->file)file_unref(child->file);
	child->file=NULL;
	child->sock=NULL;
}

static void ip4_abort(efi_domain*domain,efi_net_child*child){
	efi_net_request_abort_all(domain,&child->rx_queue,EFI_ABORTED);
	efi_net_request_abort_all(domain,&child->tx_queue,EFI_ABORTED);
}

static efi_status ip4_configure(efi_domain*domain,efi_net_child*child,const uint64_t*args){
	if(!args[1]){
		ip4_abort(domain,child);
		ip4_close_socket(child);
		child->configured=false;
		memzero(&child->ip4_config,sizeof(child->ip4_config));
		child->station_address=0;
		return EFI_SUCCESS;
	}
	if(!efi_net_capable(child->nic->state,NS_CAP_NET_RAW))return EFI_ACCESS_DENIED;
	if(child->configured)return EFI_ALREADY_STARTED;
	efi_ip4_config_data config;
	if(ip4_read(domain,&config,args[1],sizeof(config))!=EFI_SUCCESS)
		return EFI_INVALID_PARAMETER;
	ip4_close_socket(child);
	child->configured=false;
	int protocol=config.default_protocol?config.default_protocol:IPPROTO_RAW;
	int r=socket_create_file(AF_INET,SOCK_RAW|SOCK_NONBLOCK,protocol,&child->file);
	if(r)return efi_net_errno(r);
	child->sock=socket_from_file(child->file);
	if((r=efi_net_ifindex_socket(child->sock,child->nic->ifindex))!=0)goto fail;
	if(!config.use_default_address&&config.station_address.Addr[0]){
		struct sockaddr_in local={
			.sin_family=AF_INET,
			.sin_addr={.s_addr=ip4_address(&config.station_address)},
		};
		socket_address address={.length=sizeof(local)};
		memcpy(address.data,&local,sizeof(local));
		if((r=socket_bind(child->sock,&address))!=0)goto fail;
	}
	int one=1;
	socket_buffer option={.address=(uintn_t)&one,.length=sizeof(one)};
	if(config.accept_broadcast)(void)socket_setsockopt(child->sock,SOL_SOCKET,SO_BROADCAST,&option);
	int ttl=config.time_to_live?config.time_to_live:64;
	option=(socket_buffer){.address=(uintn_t)&ttl,.length=sizeof(ttl)};
	(void)socket_setsockopt(child->sock,SOL_IP,IP_TTL,&option);
	child->ip4_config=config;
	child->station_address=ip4_address(&config.station_address);
	if(config.use_default_address){
		ipv4_address_info info;
		if(!ipv4_address_get(child->nic->dev,&info))child->station_address=info.address;
	}
	child->configured=true;
	return EFI_SUCCESS;
fail:
	ip4_close_socket(child);
	return efi_net_errno(r);
}

static efi_status ip4_mode(efi_domain*domain,efi_net_child*child,const uint64_t*args){
	size_t count=efi_net_route_list(child->nic,NULL,0);
	efi_ip4_mode_data local={0};
	efi_ip4_mode_data*mode=&local;
	uintn_t routes=0;
	efi_status status=EFI_SUCCESS;
	if(count&&args[1]){
		status=efi_domain_allocate_pool(domain,efi_bs_data,
			count*sizeof(efi_ip4_route_table),&routes);
		if(status!=EFI_SUCCESS)return status;
	}
	mode->is_started=child->configured;
	mode->max_packet_size=child->nic->mode.max_packet_size-EFI_NET_ETH_HEADER;
	mode->config_data=child->ip4_config;
	mode->is_configured=ipv4_address_on_device(child->nic->dev,child->station_address);
	mode->route_count=(uint32_t)count;
	if(count&&routes){
		mode->route_table=(void*)routes;
		size_t actual=efi_net_route_list(child->nic,(efi_ip4_route_table*)mm_phys_to_virt(routes),count);
		if(!actual){
			(void)efi_domain_free_pool(domain,routes);
			return EFI_DEVICE_ERROR;
		}
		mode->route_count=(uint32_t)actual;
	}
	if(args[1]&&ip4_write(domain,args[1],mode,sizeof(*mode))!=EFI_SUCCESS)goto invalid;
	if(routes&&args[1]){
		status=ip4_write(domain,args[1]+offsetof(efi_ip4_mode_data,route_table),
			&routes,sizeof(routes));
		if(status!=EFI_SUCCESS)goto invalid;
		routes=0;
	}
	if(args[2]){
		efi_managed_network_config_data mnp={
			.protocol_type_filter=0xffff,
			.enable_unicast_receive=1,
			.enable_multicast_receive=1,
			.enable_broadcast_receive=1,
			.enable_promiscuous_receive=child->ip4_config.accept_promiscuous,
		};
		if(ip4_write(domain,args[2],&mnp,sizeof(mnp))!=EFI_SUCCESS)goto invalid;
	}
	if(args[3]&&ip4_write(domain,args[3],&child->nic->mode,sizeof(child->nic->mode))!=EFI_SUCCESS)
		goto invalid;
	return EFI_SUCCESS;
invalid:
	if(routes)(void)efi_domain_free_pool(domain,routes);
	return EFI_INVALID_PARAMETER;
}

static efi_status ip4_tx_try(efi_domain*domain,efi_net_child*child){
	efi_net_request*request=efi_net_request_head(&child->tx_queue);
	if(!request)return EFI_SUCCESS;
	if(!child->sock){
		efi_net_request_complete(domain,request,EFI_DEVICE_ERROR);
		return EFI_SUCCESS;
	}
	struct sockaddr_in destination={
		.sin_family=AF_INET,
		.sin_addr={.s_addr=request->address},
	};
	socket_address address={.length=sizeof(destination)};
	memcpy(address.data,&destination,sizeof(destination));
	socket_iovec iov={.base=(uintn_t)request->scratch,.length=request->length};
	socket_message message={
		.mm=NULL,
		.iov=&iov,
		.iov_count=1,
		.length=request->length,
		.name=address,
		.has_name=true,
		.flags=MSG_DONTWAIT|MSG_NOSIGNAL,
	};
	size_t sent=0;
	int r=socket_sendmsg(child->sock,&message,&sent);
	if(r==EAGAIN||r==EINTR){
		request->retry=true;
		return EFI_NOT_READY;
	}
	request->retry=false;
	if(!r&&sent!=request->length)r=EIO;
	efi_net_request_complete(domain,request,r?efi_net_errno(r):EFI_SUCCESS);
	return EFI_SUCCESS;
}

static efi_status ip4_transmit(efi_domain*domain,efi_net_child*child,const uint64_t*args){
	if(!child->configured)return EFI_NOT_STARTED;
	if(child->ip4_config.raw_data)return EFI_UNSUPPORTED;
	efi_ip4_completion_token token;
	efi_status status=ip4_read(domain,&token,args[1],sizeof(token));
	if(status!=EFI_SUCCESS||!token.event||!token.packet.tx_data)return EFI_INVALID_PARAMETER;
	efi_ip4_transmit_data tx;
	status=ip4_read(domain,&tx,(uintn_t)token.packet.tx_data,sizeof(tx));
	if(status!=EFI_SUCCESS||tx.options_length||!tx.total_data_length||
		!tx.fragment_count||tx.fragment_count>EFI_NET_FRAGMENT_MAX||
		tx.total_data_length>EFI_NET_IO_MAX)return EFI_INVALID_PARAMETER;
	uint32_t destination=ip4_address(&tx.destination_address);
	if(!destination)return EFI_INVALID_PARAMETER;
	uint8_t protocol=child->ip4_config.default_protocol?:IPPROTO_RAW;
	if(tx.override_data){
		efi_ip4_override_data override;
		if(ip4_read(domain,&override,(uintn_t)tx.override_data,sizeof(override))!=EFI_SUCCESS)
			return EFI_INVALID_PARAMETER;
		if(override.protocol&&override.protocol!=protocol)return EFI_UNSUPPORTED;
	}
	void*buffer=malloc(tx.total_data_length);
	if(!buffer)return EFI_OUT_OF_RESOURCES;
	status=ip4_copy_fragments(domain,
		(uintn_t)token.packet.tx_data+offsetof(efi_ip4_transmit_data,fragment_table),
		tx.fragment_count,tx.total_data_length,buffer);
	if(status!=EFI_SUCCESS){
		free(buffer);
		return EFI_INVALID_PARAMETER;
	}
	if((status=efi_net_request_begin(domain,&child->tx_queue,EFI_NET_REQUEST_TRANSMIT,
		args[1],(uintn_t)token.packet.tx_data,0,tx.total_data_length))!=EFI_SUCCESS){
		free(buffer);
		return status;
	}
	efi_net_request*request=efi_net_request_head(&child->tx_queue);
	request->scratch=buffer;
	request->scratch_length=tx.total_data_length;
	request->address=destination;
	status=ip4_tx_try(domain,child);
	if(status==EFI_NOT_READY)status=EFI_SUCCESS;
	return status;
}

static efi_status ip4_rx_build(
	efi_domain*domain,efi_net_child*child,uintn_t token_address,
	const uint8_t*packet,size_t length
){
	if(length<sizeof(struct iphdr))return EFI_DEVICE_ERROR;
	const struct iphdr*header=(const struct iphdr*)packet;
	size_t header_length=header->ihl*4U;
	if(header->version!=IPVERSION||header_length<sizeof(*header)||
		header_length>length)return EFI_DEVICE_ERROR;
	size_t total=ntohs(header->tot_len);
	if(!total||total>length||total<header_length)return EFI_DEVICE_ERROR;
	size_t options=header_length-sizeof(efi_ip4_header);
	size_t payload=total-header_length;
	size_t data_offset=offsetof(efi_ip4_receive_data,fragment_table)+
		sizeof(efi_ip4_fragment_data);
	size_t header_offset=data_offset;
	size_t options_offset=header_offset+sizeof(efi_ip4_header);
	size_t payload_offset=options_offset+options;
	size_t size=payload_offset+payload;
	uintn_t pool=0,signal=0;
	efi_status status=efi_net_rx_alloc(domain,child,size,&pool,&signal);
	if(status!=EFI_SUCCESS)return status;
	efi_ip4_receive_data*rx=(void*)mm_phys_to_virt(pool);
	memzero(rx,size);
	rx->recycle_signal=(void*)signal;
	rx->header_length=(uint32_t)header_length;
	rx->header=(void*)(pool+header_offset);
	rx->options_length=(uint32_t)options;
	rx->options=options?(void*)(pool+options_offset):NULL;
	rx->data_length=(uint32_t)payload;
	rx->fragment_count=1;
	rx->fragment_table[0].fragment_length=(uint32_t)payload;
	rx->fragment_table[0].fragment_buffer=(void*)(pool+payload_offset);
	memcpy((uint8_t*)rx+header_offset,packet,sizeof(efi_ip4_header));
	if(options)memcpy((uint8_t*)rx+options_offset,packet+sizeof(efi_ip4_header),options);
	if(payload)memcpy((uint8_t*)rx+payload_offset,packet+header_length,payload);
	if(ip4_write(domain,token_address+offsetof(efi_ip4_completion_token,packet),
		&pool,sizeof(pool))!=EFI_SUCCESS){
		efi_net_rx_discard(domain,child,pool);
		return EFI_INVALID_PARAMETER;
	}
	return EFI_SUCCESS;
}

efi_status efi_net_test_ip4_rx_build(
	efi_domain*domain,efi_net_child*child,uintn_t token,const uint8_t*packet,size_t length
){
	return ip4_rx_build(domain,child,token,packet,length);
}

static efi_status ip4_rx_try(efi_domain*domain,efi_net_child*child){
	efi_net_request*request=efi_net_request_head(&child->rx_queue);
	if(!request)return EFI_SUCCESS;
	efi_net_rx_recycle(domain,child);
	if(!request->scratch){
		request->scratch=malloc(EFI_NET_IO_MAX);
		if(!request->scratch){
			efi_net_request_complete(domain,request,EFI_OUT_OF_RESOURCES);
			return EFI_SUCCESS;
		}
		request->scratch_length=EFI_NET_IO_MAX;
	}
	size_t read=0;
	int r=file_read(child->file,request->scratch,request->scratch_length,&read);
	if(r==EAGAIN||r==EINTR){
		request->retry=true;
		return EFI_NOT_READY;
	}
	if(r){
		efi_net_request_complete(domain,request,efi_net_errno(r));
		return EFI_SUCCESS;
	}
	if(!read){
		request->retry=true;
		return EFI_NOT_READY;
	}
	efi_status status=ip4_rx_build(domain,child,request->token,request->scratch,read);
	if(status==EFI_DEVICE_ERROR)return EFI_NOT_READY;
	efi_net_request_complete(domain,request,status);
	return EFI_SUCCESS;
}

static efi_status ip4_receive(efi_domain*domain,efi_net_child*child,const uint64_t*args){
	if(!child->configured)return EFI_NOT_STARTED;
	efi_ip4_completion_token token;
	efi_status status=ip4_read(domain,&token,args[1],sizeof(token));
	if(status!=EFI_SUCCESS||!token.event)return EFI_INVALID_PARAMETER;
	if((status=efi_net_request_begin(domain,&child->rx_queue,EFI_NET_REQUEST_RECEIVE,
		args[1],0,0,0))!=EFI_SUCCESS)return status;
	status=ip4_rx_try(domain,child);
	if(status==EFI_NOT_READY)status=EFI_SUCCESS;
	return status;
}

static efi_status ip4_cancel(efi_domain*domain,efi_net_child*child,const uint64_t*args){
	efi_net_request_queue*queues[]={&child->rx_queue,&child->tx_queue};
	if(!args[1]){
		ip4_abort(domain,child);
		return EFI_SUCCESS;
	}
	for(size_t q=0;q<ARRAY_SIZE(queues);q++)
		for(list*l=list_first(queues[q]->pending);l;l=list_next(l)){
			container_val(request,l,efi_net_request,node);
			if(request->token!=(uintn_t)args[1])continue;
			efi_net_request_complete(domain,request,EFI_ABORTED);
			return EFI_SUCCESS;
		}
	return EFI_NOT_FOUND;
}

static efi_status ip4_groups(efi_domain*domain,efi_net_child*child,const uint64_t*args){
	(void)domain;
	(void)child;
	(void)args;
	return EFI_UNSUPPORTED;
}

static efi_status ip4_routes_change(efi_domain*domain,efi_net_child*child,const uint64_t*args){
	if(!efi_net_capable(child->nic->state,NS_CAP_NET_ADMIN))return EFI_ACCESS_DENIED;
	if(!child->configured)return EFI_NOT_STARTED;
	if(!args[2]||!args[3])return EFI_INVALID_PARAMETER;
	efi_ipv4_address subnet,mask,gateway={0};
	if(!efi_provider_user_range(domain->mm,args[2],sizeof(subnet),VM_READ)||
		!efi_provider_user_range(domain->mm,args[3],sizeof(mask),VM_READ))
		return EFI_INVALID_PARAMETER;
	if(mm_copy_from_user(domain->mm,&subnet,args[2],sizeof(subnet))||
		mm_copy_from_user(domain->mm,&mask,args[3],sizeof(mask)))
		return EFI_INVALID_PARAMETER;
	if(args[4]){
		if(!efi_provider_user_range(domain->mm,args[4],sizeof(gateway),VM_READ)||
			mm_copy_from_user(domain->mm,&gateway,args[4],sizeof(gateway)))
			return EFI_INVALID_PARAMETER;
	}
	ipv4_route_info route={
		.ifindex=child->nic->ifindex,
		.destination=ip4_address(&subnet),
		.netmask=ip4_address(&mask),
		.gateway=ip4_address(&gateway),
		.flags=RTF_UP,
	};
	if(route.gateway)route.flags|=RTF_GATEWAY;
	int r;
	if(args[1])r=ipv4_route_delete_owned(&route,child->backing);
	else r=ipv4_route_add_owned(&route,child->backing);
	if(r)return efi_net_errno(r);
	if(!args[1]&&child->route_count<ARRAY_SIZE(child->route))
		child->route[child->route_count++]=(efi_ip4_route_table){
			.subnet_address=subnet,
			.subnet_mask=mask,
			.gateway_address=gateway,
		};
	return EFI_SUCCESS;
}

efi_status efi_net_ip4(efi_domain*domain,efi_net_child*child,unsigned method,const uint64_t*args){
	if(child->kind!=EFI_NET_CHILD_IP4||args[0]!=child->backing)return EFI_INVALID_PARAMETER;
	switch(method){
		case EFI_NET_IP4_GET_MODE_DATA:return ip4_mode(domain,child,args);
		case EFI_NET_IP4_CONFIGURE:return ip4_configure(domain,child,args);
		case EFI_NET_IP4_GROUPS:return ip4_groups(domain,child,args);
		case EFI_NET_IP4_ROUTES:return ip4_routes_change(domain,child,args);
		case EFI_NET_IP4_TRANSMIT:return ip4_transmit(domain,child,args);
		case EFI_NET_IP4_RECEIVE:return ip4_receive(domain,child,args);
		case EFI_NET_IP4_CANCEL:return ip4_cancel(domain,child,args);
		case EFI_NET_IP4_POLL:
			if(!child->configured)return EFI_NOT_STARTED;
			if(efi_net_request_pending(&child->tx_queue)&&child->sock)(void)ip4_tx_try(domain,child);
			if(efi_net_request_pending(&child->rx_queue)&&child->sock)(void)ip4_rx_try(domain,child);
			return EFI_SUCCESS;
		default:return EFI_UNSUPPORTED;
	}
}

void efi_net_ip4_pump(efi_net_child*child){
	efi_domain*domain=child->nic->state->domain;
	while(efi_net_request_pending(&child->tx_queue)&&child->sock&&
		ip4_tx_try(domain,child)==EFI_SUCCESS);
	while(efi_net_request_pending(&child->rx_queue)&&child->sock&&
		ip4_rx_try(domain,child)==EFI_SUCCESS);
}
