/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"network-private.h"
#include<net/route.h>
#include<netinet/in.h>
#include<netinet/ip.h>
#include<netinet/udp.h>

static uint32_t udp4_address(const efi_ipv4_address*address){
	uint32_t value;
	memcpy(&value,address->Addr,sizeof(value));
	return value;
}

static efi_status udp4_read(efi_domain*domain,void*data,uintn_t address,size_t size){
	if(!address||!efi_provider_user_range(domain->mm,address,size,VM_READ))
		return EFI_INVALID_PARAMETER;
	if(mm_copy_from_user(domain->mm,data,address,size))return EFI_INVALID_PARAMETER;
	return EFI_SUCCESS;
}

static efi_status udp4_write(efi_domain*domain,uintn_t address,const void*data,size_t size){
	if(!address||!efi_provider_user_range(domain->mm,address,size,VM_WRITE))
		return EFI_INVALID_PARAMETER;
	if(mm_copy_to_user(domain->mm,address,data,size))return EFI_INVALID_PARAMETER;
	return EFI_SUCCESS;
}

static void udp4_close(efi_net_child*child){
	if(child->file)file_unref(child->file);
	child->file=NULL;
	child->sock=NULL;
}

static uint32_t udp4_local_address(efi_net_child*child){
	if(child->station_address)return child->station_address;
	ipv4_address_info info;
	if(ipv4_address_get(child->nic->dev,&info)==0)return info.address;
	return 0;
}

static void udp4_abort(efi_domain*domain,efi_net_child*child){
	efi_net_request_abort_all(domain,&child->rx_queue,EFI_ABORTED);
	efi_net_request_abort_all(domain,&child->tx_queue,EFI_ABORTED);
}

static efi_status udp4_configure(efi_domain*domain,efi_net_child*child,const uint64_t*args){
	if(!args[1]){
		udp4_abort(domain,child);
		udp4_close(child);
		child->configured=false;
		memzero(&child->udp4_config,sizeof(child->udp4_config));
		child->station_address=0;
		child->station_port=0;
		child->remote_address=0;
		child->remote_port=0;
		return EFI_SUCCESS;
	}
	if(child->configured)return EFI_ALREADY_STARTED;
	efi_udp4_config_data config;
	if(udp4_read(domain,&config,args[1],sizeof(config))!=EFI_SUCCESS)
		return EFI_INVALID_PARAMETER;
	if(config.station_port<1024&&config.station_port&&
		!efi_net_capable(child->nic->state,NS_CAP_NET_BIND_SERVICE))return EFI_ACCESS_DENIED;
	udp4_close(child);
	child->configured=false;
	int r=socket_create_file(AF_INET,SOCK_DGRAM|SOCK_NONBLOCK,IPPROTO_UDP,&child->file);
	if(r)return efi_net_errno(r);
	child->sock=socket_from_file(child->file);
	if((r=efi_net_ifindex_socket(child->sock,child->nic->ifindex))!=0)goto fail;
	uint32_t local=udp4_address(&config.station_address);
	{
		struct sockaddr_in bind_address={
			.sin_family=AF_INET,
			.sin_addr={.s_addr=config.use_default_address?0:local},
			.sin_port=htons(config.station_port),
		};
		socket_address address={.length=sizeof(bind_address)};
		memcpy(address.data,&bind_address,sizeof(bind_address));
		if((r=socket_bind(child->sock,&address))!=0)goto fail;
	}
	socket_address bound;
	if((r=socket_getname(child->sock,&bound,false))!=0)goto fail;
	const struct sockaddr_in*name=(const void*)bound.data;
	if(bound.length<sizeof(*name)||name->sin_family!=AF_INET){
		r=EINVAL;
		goto fail;
	}
	config.station_port=ntohs(name->sin_port);
	if(!config.use_default_address&&!local)local=name->sin_addr.s_addr;
	int one=config.accept_broadcast?1:0;
	socket_buffer option={.address=(uintn_t)&one,.length=sizeof(one)};
	if(one)(void)socket_setsockopt(child->sock,SOL_SOCKET,SO_BROADCAST,&option);
	int ttl=config.time_to_live?config.time_to_live:64;
	option=(socket_buffer){.address=(uintn_t)&ttl,.length=sizeof(ttl)};
	(void)socket_setsockopt(child->sock,SOL_IP,IP_TTL,&option);
	if(config.type_of_service){
		int tos=config.type_of_service;
		option=(socket_buffer){.address=(uintn_t)&tos,.length=sizeof(tos)};
		(void)socket_setsockopt(child->sock,SOL_IP,IP_TOS,&option);
	}
	if(config.do_not_fragment){
		int pmtu=IP_PMTUDISC_DO;
		option=(socket_buffer){.address=(uintn_t)&pmtu,.length=sizeof(pmtu)};
		(void)socket_setsockopt(child->sock,SOL_IP,IP_MTU_DISCOVER,&option);
	}
	child->udp4_config=config;
	child->station_address=local;
	if(config.use_default_address){
		ipv4_address_info info;
		if(!ipv4_address_get(child->nic->dev,&info))child->station_address=info.address;
	}
	child->station_port=config.station_port;
	child->remote_address=udp4_address(&config.remote_address);
	child->remote_port=config.remote_port;
	child->configured=true;
	return EFI_SUCCESS;
fail:
	udp4_close(child);
	return efi_net_errno(r);
}

static efi_status udp4_mode(efi_domain*domain,efi_net_child*child,const uint64_t*args){
	size_t count=efi_net_route_list(child->nic,NULL,0);
	efi_ip4_mode_data mode={0};
	efi_ip4_mode_data*ip4=&mode;
	uintn_t routes=0;
	efi_status status=EFI_SUCCESS;
	if(count&&args[2]){
		status=efi_domain_allocate_pool(domain,efi_bs_data,
			count*sizeof(efi_ip4_route_table),&routes);
		if(status!=EFI_SUCCESS)return status;
	}
	ip4->is_started=child->configured;
	ip4->max_packet_size=child->nic->mode.max_packet_size-EFI_NET_ETH_HEADER;
	ip4->is_configured=ipv4_address_on_device(child->nic->dev,udp4_local_address(child));
	ip4->config_data.default_protocol=IPPROTO_UDP;
	ip4->config_data.use_default_address=child->udp4_config.use_default_address;
	ip4->config_data.time_to_live=child->udp4_config.time_to_live;
	ip4->route_count=(uint32_t)count;
	if(count&&routes){
		ip4->route_table=(void*)routes;
		size_t actual=efi_net_route_list(child->nic,(efi_ip4_route_table*)mm_phys_to_virt(routes),count);
		if(!actual){
			status=EFI_DEVICE_ERROR;
			goto done;
		}
		ip4->route_count=(uint32_t)actual;
	}
	if(args[1]&&(status=udp4_write(domain,args[1],&child->udp4_config,sizeof(child->udp4_config)))!=EFI_SUCCESS)
		goto done;
	if(args[2]&&(status=udp4_write(domain,args[2],ip4,sizeof(*ip4)))!=EFI_SUCCESS)goto done;
	if(routes&&args[2]){
		status=udp4_write(domain,args[2]+offsetof(efi_ip4_mode_data,route_table),
			&routes,sizeof(routes));
		if(status!=EFI_SUCCESS)goto done;
		routes=0;
	}
	if(args[3]){
		efi_managed_network_config_data mnp={
			.protocol_type_filter=0xffff,
			.enable_unicast_receive=1,
			.enable_multicast_receive=1,
			.enable_broadcast_receive=1,
			.enable_promiscuous_receive=child->udp4_config.accept_promiscuous,
		};
		if((status=udp4_write(domain,args[3],&mnp,sizeof(mnp)))!=EFI_SUCCESS)goto done;
	}
	if(args[4]&&(status=udp4_write(domain,args[4],&child->nic->mode,sizeof(child->nic->mode)))!=EFI_SUCCESS)
		goto done;
done:
	if(status!=EFI_SUCCESS&&routes)(void)efi_domain_free_pool(domain,routes);
	return status;
}

static efi_status udp4_fragments(
	efi_domain*domain,uintn_t table,uint32_t count,size_t total,void*buffer
){
	if(!count||count>EFI_NET_FRAGMENT_MAX||total>EFI_NET_IO_MAX)
		return EFI_INVALID_PARAMETER;
	size_t offset=0;
	for(uint32_t i=0;i<count;i++){
		efi_udp4_fragment_data fragment;
		efi_status status=udp4_read(domain,&fragment,table+i*sizeof(fragment),sizeof(fragment));
		if(status!=EFI_SUCCESS)return status;
		if(fragment.fragment_length>total-offset)return EFI_INVALID_PARAMETER;
		status=udp4_read(domain,(uint8_t*)buffer+offset,(uintn_t)fragment.fragment_buffer,
			fragment.fragment_length);
		if(status!=EFI_SUCCESS)return status;
		offset+=fragment.fragment_length;
	}
	return offset==total?EFI_SUCCESS:EFI_INVALID_PARAMETER;
}

static efi_status udp4_tx_try(efi_domain*domain,efi_net_child*child){
	efi_net_request*request=efi_net_request_head(&child->tx_queue);
	if(!request)return EFI_SUCCESS;
	if(!child->sock){
		efi_net_request_complete(domain,request,EFI_DEVICE_ERROR);
		return EFI_SUCCESS;
	}
	struct sockaddr_in remote={
		.sin_family=AF_INET,
		.sin_addr={.s_addr=request->address},
		.sin_port=htons(request->port),
	};
	socket_address address={.length=sizeof(remote)};
	memcpy(address.data,&remote,sizeof(remote));
	socket_iovec iov={.base=(uintn_t)request->scratch,.length=request->length};
	socket_message message={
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

static efi_status udp4_transmit(efi_domain*domain,efi_net_child*child,const uint64_t*args){
	if(!child->configured)return EFI_NOT_STARTED;
	efi_udp4_completion_token token;
	if(udp4_read(domain,&token,args[1],sizeof(token))!=EFI_SUCCESS||!token.event||
		!token.packet.tx_data)
		return EFI_INVALID_PARAMETER;
	efi_udp4_transmit_data tx;
	efi_status status=udp4_read(domain,&tx,(uintn_t)token.packet.tx_data,sizeof(tx));
	if(status!=EFI_SUCCESS||!tx.fragment_count||tx.fragment_count>EFI_NET_FRAGMENT_MAX||
		!tx.data_length||tx.data_length>EFI_NET_IO_MAX)return EFI_INVALID_PARAMETER;
	efi_udp4_session_data session={0};
	if(tx.udp_session_data){
		status=udp4_read(domain,&session,(uintn_t)tx.udp_session_data,sizeof(session));
		if(status!=EFI_SUCCESS)return EFI_INVALID_PARAMETER;
	}
	if(session.source_port&&session.source_port!=child->station_port)
		return EFI_INVALID_PARAMETER;
	uint32_t destination=udp4_address(&session.destination_address);
	if(!destination)destination=child->remote_address;
	uint16_t port=session.destination_port?session.destination_port:child->remote_port;
	if(!destination||!port)return EFI_INVALID_PARAMETER;
	void*buffer=malloc(tx.data_length);
	if(!buffer)return EFI_OUT_OF_RESOURCES;
	status=udp4_fragments(domain,
		(uintn_t)token.packet.tx_data+offsetof(efi_udp4_transmit_data,fragment_table),
		tx.fragment_count,tx.data_length,buffer);
	if(status!=EFI_SUCCESS){
		free(buffer);
		return EFI_INVALID_PARAMETER;
	}
	status=efi_net_request_begin(domain,&child->tx_queue,EFI_NET_REQUEST_TRANSMIT,
		args[1],(uintn_t)token.packet.tx_data,0,tx.data_length);
	if(status!=EFI_SUCCESS){
		free(buffer);
		return status;
	}
	efi_net_request*request=efi_net_request_head(&child->tx_queue);
	request->scratch=buffer;
	request->scratch_length=tx.data_length;
	request->address=destination;
	request->port=port;
	status=udp4_tx_try(domain,child);
	return status==EFI_NOT_READY?EFI_SUCCESS:status;
}

static efi_status udp4_rx_try(efi_domain*domain,efi_net_child*child){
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
	socket_iovec iov={.base=(uintn_t)request->scratch,.length=request->scratch_length};
	socket_message message={
		.iov=&iov,
		.iov_count=1,
		.length=request->scratch_length,
		.has_name=true,
		.flags=MSG_DONTWAIT,
	};
	int r=socket_recvmsg(child->sock,&message,&read);
	if(r==EAGAIN||r==EINTR){
		request->retry=true;
		return EFI_NOT_READY;
	}
	if(r){
		efi_net_request_complete(domain,request,efi_net_errno(r));
		return EFI_SUCCESS;
	}
	const struct sockaddr_in*source=(const void*)message.name.data;
	if(message.name.length<sizeof(*source)||source->sin_family!=AF_INET)return EFI_NOT_READY;
	uint32_t source_address=source->sin_addr.s_addr;
	uint16_t source_port=ntohs(source->sin_port);
	if(child->remote_port&&source_port!=child->remote_port)return EFI_NOT_READY;
	if(child->remote_address&&source_address!=child->remote_address)return EFI_NOT_READY;
	uint32_t local=udp4_local_address(child);
	if(!local)local=child->station_address;
	size_t offset=offsetof(efi_udp4_receive_data,fragment_table)+sizeof(efi_udp4_fragment_data);
	size_t total=offset+read;
	uintn_t pool=0,signal=0;
	efi_status status=efi_net_rx_alloc(domain,child,total,&pool,&signal);
	if(status!=EFI_SUCCESS)return status;
	efi_udp4_receive_data*rx=(void*)mm_phys_to_virt(pool);
	memzero(rx,total);
	rx->recycle_signal=(void*)signal;
	memcpy(rx->udp_session.source_address.Addr,&source_address,sizeof(source_address));
	memcpy(rx->udp_session.destination_address.Addr,&local,sizeof(local));
	rx->udp_session.source_port=source_port;
	rx->udp_session.destination_port=child->station_port;
	rx->data_length=(uint32_t)read;
	rx->fragment_count=1;
	rx->fragment_table[0].fragment_length=(uint32_t)read;
	rx->fragment_table[0].fragment_buffer=(void*)(pool+offset);
	memcpy((uint8_t*)rx+offset,request->scratch,read);
	status=udp4_write(domain,
		request->token+offsetof(efi_udp4_completion_token,packet),
		&pool,sizeof(pool));
	efi_net_request_complete(domain,request,status);
	return EFI_SUCCESS;
}

static efi_status udp4_receive(efi_domain*domain,efi_net_child*child,const uint64_t*args){
	if(!child->configured)return EFI_NOT_STARTED;
	efi_udp4_completion_token token;
	if(udp4_read(domain,&token,args[1],sizeof(token))!=EFI_SUCCESS||!token.event)
		return EFI_INVALID_PARAMETER;
	efi_status status=efi_net_request_begin(domain,&child->rx_queue,EFI_NET_REQUEST_RECEIVE,
		args[1],0,0,0);
	if(status!=EFI_SUCCESS)return status;
	status=udp4_rx_try(domain,child);
	return status==EFI_NOT_READY?EFI_SUCCESS:status;
}

static efi_status udp4_cancel(efi_domain*domain,efi_net_child*child,const uint64_t*args){
	efi_net_request_queue*queues[]={&child->rx_queue,&child->tx_queue};
	if(!args[1]){
		udp4_abort(domain,child);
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

static efi_status udp4_routes_change(efi_domain*domain,efi_net_child*child,const uint64_t*args){
	if(!efi_net_capable(child->nic->state,NS_CAP_NET_ADMIN))return EFI_ACCESS_DENIED;
	if(!child->configured)return EFI_NOT_STARTED;
	if(!args[2]||!args[3])return EFI_INVALID_PARAMETER;
	efi_ipv4_address subnet,mask,gateway={0};
	if(udp4_read(domain,&subnet,args[2],sizeof(subnet))!=EFI_SUCCESS||
		udp4_read(domain,&mask,args[3],sizeof(mask))!=EFI_SUCCESS)return EFI_INVALID_PARAMETER;
	if(args[4]&&udp4_read(domain,&gateway,args[4],sizeof(gateway))!=EFI_SUCCESS)
		return EFI_INVALID_PARAMETER;
	ipv4_route_info route={
		.ifindex=child->nic->ifindex,
		.destination=udp4_address(&subnet),
		.netmask=udp4_address(&mask),
		.gateway=udp4_address(&gateway),
		.flags=RTF_UP,
	};
	if(route.gateway)route.flags|=RTF_GATEWAY;
	int r=args[1]?ipv4_route_delete_owned(&route,child->backing):ipv4_route_add_owned(&route,child->backing);
	if(r)return efi_net_errno(r);
	if(!args[1]&&child->route_count<ARRAY_SIZE(child->route))
		child->route[child->route_count++]=(efi_ip4_route_table){
			.subnet_address=subnet,
			.subnet_mask=mask,
			.gateway_address=gateway,
		};
	return EFI_SUCCESS;
}

efi_status efi_net_udp4(efi_domain*domain,efi_net_child*child,unsigned method,const uint64_t*args){
	if(child->kind!=EFI_NET_CHILD_UDP4||args[0]!=child->backing)return EFI_INVALID_PARAMETER;
	switch(method){
		case EFI_NET_UDP4_GET_MODE_DATA:return udp4_mode(domain,child,args);
		case EFI_NET_UDP4_CONFIGURE:return udp4_configure(domain,child,args);
		case EFI_NET_UDP4_GROUPS:return EFI_UNSUPPORTED;
		case EFI_NET_UDP4_ROUTES:return udp4_routes_change(domain,child,args);
		case EFI_NET_UDP4_TRANSMIT:return udp4_transmit(domain,child,args);
		case EFI_NET_UDP4_RECEIVE:return udp4_receive(domain,child,args);
		case EFI_NET_UDP4_CANCEL:return udp4_cancel(domain,child,args);
		case EFI_NET_UDP4_POLL:
			if(efi_net_request_pending(&child->tx_queue))(void)udp4_tx_try(domain,child);
			if(efi_net_request_pending(&child->rx_queue))(void)udp4_rx_try(domain,child);
			return EFI_SUCCESS;
		default:return EFI_UNSUPPORTED;
	}
}

void efi_net_udp4_pump(efi_net_child*child){
	efi_domain*domain=child->nic->state->domain;
	while(efi_net_request_pending(&child->tx_queue)&&child->sock&&
		udp4_tx_try(domain,child)==EFI_SUCCESS);
	while(efi_net_request_pending(&child->rx_queue)&&child->sock&&
		udp4_rx_try(domain,child)==EFI_SUCCESS);
}
