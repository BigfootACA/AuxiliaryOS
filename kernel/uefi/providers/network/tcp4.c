/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"network-private.h"
#include<net/route.h>
#include<netinet/in.h>

static uint32_t tcp4_address(const efi_ipv4_address*address){
	uint32_t value;
	memcpy(&value,address->Addr,sizeof(value));
	return value;
}

static efi_status tcp4_read(efi_domain*domain,void*data,uintn_t address,size_t size){
	if(!address||!efi_provider_user_range(domain->mm,address,size,VM_READ))
		return EFI_INVALID_PARAMETER;
	if(mm_copy_from_user(domain->mm,data,address,size))return EFI_INVALID_PARAMETER;
	return EFI_SUCCESS;
}

static efi_status tcp4_write(efi_domain*domain,uintn_t address,const void*data,size_t size){
	if(!address||!efi_provider_user_range(domain->mm,address,size,VM_WRITE))
		return EFI_INVALID_PARAMETER;
	if(mm_copy_to_user(domain->mm,address,data,size))return EFI_INVALID_PARAMETER;
	return EFI_SUCCESS;
}

static void tcp4_close_socket(efi_net_child*child){
	if(child->file)file_unref(child->file);
	child->file=NULL;
	child->sock=NULL;
}

static uint32_t tcp4_local_address(efi_net_child*child){
	if(child->station_address)return child->station_address;
	ipv4_address_info info;
	if(ipv4_address_get(child->nic->dev,&info)==0)return info.address;
	return 0;
}

static void tcp4_sockaddr(uint32_t address,uint16_t port,socket_address*output){
	struct sockaddr_in value={
		.sin_family=AF_INET,
		.sin_addr={.s_addr=address},
		.sin_port=htons(port),
	};
	memzero(output,sizeof(*output));
	output->length=sizeof(value);
	memcpy(output->data,&value,sizeof(value));
}

static void tcp4_abort(efi_domain*domain,efi_net_child*child){
	efi_net_request_abort_all(domain,&child->rx_queue,EFI_ABORTED);
	efi_net_request_abort_all(domain,&child->tx_queue,EFI_ABORTED);
	efi_net_request_abort_all(domain,&child->connect_queue,EFI_ABORTED);
	efi_net_request_abort_all(domain,&child->accept_queue,EFI_ABORTED);
	efi_net_request_abort_all(domain,&child->close_queue,EFI_ABORTED);
}

static efi_status tcp4_configure(efi_domain*domain,efi_net_child*child,const uint64_t*args){
	if(!args[1]){
		tcp4_abort(domain,child);
		tcp4_close_socket(child);
		child->configured=false;
		child->passive=false;
		child->connecting=false;
		child->closed=true;
		memzero(&child->tcp4_config,sizeof(child->tcp4_config));
		memzero(&child->tcp4_option,sizeof(child->tcp4_option));
		return EFI_SUCCESS;
	}
	if(child->configured)return EFI_ALREADY_STARTED;
	efi_tcp4_config_data config;
	efi_status status=tcp4_read(domain,&config,args[1],sizeof(config));
	if(status!=EFI_SUCCESS)return status;
	if(!config.access_point.active_flag&&!config.access_point.station_port)
		return EFI_INVALID_PARAMETER;
	if(config.access_point.active_flag&&(!tcp4_address(&config.access_point.remote_address)||
		!config.access_point.remote_port))return EFI_INVALID_PARAMETER;
	if(config.access_point.station_port<1024&&config.access_point.station_port&&
		!efi_net_capable(child->nic->state,NS_CAP_NET_BIND_SERVICE))return EFI_ACCESS_DENIED;
	efi_tcp4_option option;
	if(config.control_option){
		status=tcp4_read(domain,&option,(uintn_t)config.control_option,sizeof(option));
		if(status!=EFI_SUCCESS)return status;
	}else memzero(&option,sizeof(option));
	child->tcp4_config=config;
	child->tcp4_option=option;
	int r=socket_create_file(AF_INET,SOCK_STREAM|SOCK_NONBLOCK,IPPROTO_TCP,&child->file);
	if(r)return efi_net_errno(r);
	child->sock=socket_from_file(child->file);
	if((r=efi_net_ifindex_socket(child->sock,child->nic->ifindex))!=0)goto fail;
	uint32_t local=config.access_point.use_default_address?0:
		tcp4_address(&config.access_point.station_address);
	if(!config.access_point.use_default_address||config.access_point.station_port){
		socket_address bind_address;
		tcp4_sockaddr(local,config.access_point.station_port,&bind_address);
		if((r=socket_bind(child->sock,&bind_address))!=0)goto fail;
	}
	if(!config.access_point.active_flag){
		uint32_t backlog=option.max_syn_backlog;
		if(!backlog)backlog=16;
		if(backlog>1024)backlog=1024;
		if((r=socket_listen(child->sock,(int)backlog))!=0)goto fail;
	}
	int ttl=config.time_to_live?config.time_to_live:64;
	socket_buffer value={.address=(uintn_t)&ttl,.length=sizeof(ttl)};
	(void)socket_setsockopt(child->sock,SOL_IP,IP_TTL,&value);
	child->station_address=local?local:tcp4_local_address(child);
	child->station_port=config.access_point.station_port;
	child->remote_address=tcp4_address(&config.access_point.remote_address);
	child->remote_port=config.access_point.remote_port;
	child->passive=!config.access_point.active_flag;
	child->connecting=false;
	child->closed=false;
	child->configured=true;
	return EFI_SUCCESS;
fail:
	tcp4_close_socket(child);
	child->configured=false;
	return efi_net_errno(r);
}

static efi_tcp4_connection_state tcp4_state(efi_net_child*child){
	if(!child->configured||child->closed)return efi_tcp4_state_closed;
	if(child->passive)return efi_tcp4_state_listen;
	if(child->connecting)return efi_tcp4_state_syn_sent;
	return efi_tcp4_state_established;
}

static efi_status tcp4_mode(efi_domain*domain,efi_net_child*child,const uint64_t*args){
	if(!child->configured)return EFI_NOT_STARTED;
	size_t count=efi_net_route_list(child->nic,NULL,0);
	efi_ip4_mode_data mode={0};
	efi_ip4_mode_data*ip4=&mode;
	uintn_t routes=0;
	efi_status status=EFI_SUCCESS;
	if(count&&args[3]){
		status=efi_domain_allocate_pool(domain,efi_bs_data,
			count*sizeof(efi_ip4_route_table),&routes);
		if(status!=EFI_SUCCESS)return status;
	}
	ip4->is_started=child->configured;
	ip4->max_packet_size=child->nic->mode.max_packet_size-EFI_NET_ETH_HEADER;
	ip4->is_configured=ipv4_address_on_device(child->nic->dev,tcp4_local_address(child));
	ip4->config_data.default_protocol=IPPROTO_TCP;
	ip4->config_data.use_default_address=child->tcp4_config.access_point.use_default_address;
	ip4->config_data.time_to_live=child->tcp4_config.time_to_live;
	ip4->route_count=(uint32_t)count;
	if(count&&routes){
		ip4->route_table=(void*)routes;
		if(!efi_net_route_list(child->nic,(efi_ip4_route_table*)mm_phys_to_virt(routes),count)){
			status=EFI_DEVICE_ERROR;
			goto done;
		}
	}
	efi_tcp4_connection_state state=tcp4_state(child);
	if(args[1]&&(status=tcp4_write(domain,args[1],&state,sizeof(state)))!=EFI_SUCCESS)goto done;
	if(args[2]&&(status=tcp4_write(domain,args[2],&child->tcp4_config,
		sizeof(child->tcp4_config)))!=EFI_SUCCESS)goto done;
	if(args[3]&&(status=tcp4_write(domain,args[3],ip4,sizeof(*ip4)))!=EFI_SUCCESS)goto done;
	if(routes&&args[3]){
		status=tcp4_write(domain,args[3]+offsetof(efi_ip4_mode_data,route_table),
			&routes,sizeof(routes));
		if(status!=EFI_SUCCESS)goto done;
		routes=0;
	}
	if(args[4]){
		efi_managed_network_config_data mnp={
			.protocol_type_filter=0xffff,
			.enable_unicast_receive=1,
			.enable_multicast_receive=1,
			.enable_broadcast_receive=1,
		};
		if((status=tcp4_write(domain,args[4],&mnp,sizeof(mnp)))!=EFI_SUCCESS)goto done;
	}
	if(args[5]&&(status=tcp4_write(domain,args[5],&child->nic->mode,
		sizeof(child->nic->mode)))!=EFI_SUCCESS)goto done;
done:
	if(status!=EFI_SUCCESS&&routes)(void)efi_domain_free_pool(domain,routes);
	return status;
}

static efi_status tcp4_routes_change(efi_domain*domain,efi_net_child*child,const uint64_t*args){
	if(!efi_net_capable(child->nic->state,NS_CAP_NET_ADMIN))return EFI_ACCESS_DENIED;
	if(!child->configured)return EFI_NOT_STARTED;
	if(!args[2]||!args[3])return EFI_INVALID_PARAMETER;
	efi_ipv4_address subnet,mask,gateway={0};
	efi_status status=tcp4_read(domain,&subnet,args[2],sizeof(subnet));
	if(status!=EFI_SUCCESS)return status;
	if((status=tcp4_read(domain,&mask,args[3],sizeof(mask)))!=EFI_SUCCESS)return status;
	if(args[4]&&(status=tcp4_read(domain,&gateway,args[4],sizeof(gateway)))!=EFI_SUCCESS)
		return status;
	ipv4_route_info route={
		.ifindex=child->nic->ifindex,
		.destination=tcp4_address(&subnet),
		.netmask=tcp4_address(&mask),
		.gateway=tcp4_address(&gateway),
		.flags=RTF_UP,
	};
	if(route.gateway)route.flags|=RTF_GATEWAY;
	int r=args[1]?ipv4_route_delete_owned(&route,child->backing):
		ipv4_route_add_owned(&route,child->backing);
	if(r)return efi_net_errno(r);
	if(!args[1]&&child->route_count<ARRAY_SIZE(child->route))
		child->route[child->route_count++]=(efi_ip4_route_table){
			.subnet_address=subnet,
			.subnet_mask=mask,
			.gateway_address=gateway,
		};
	return EFI_SUCCESS;
}

static efi_status tcp4_connect_try(efi_domain*domain,efi_net_child*child){
	efi_net_request*request=efi_net_request_head(&child->connect_queue);
	if(!request)return EFI_SUCCESS;
	if(!child->sock)goto failed;
	if(child->sock->state==SOCKET_CONNECTED){
		child->connecting=false;
		efi_net_request_complete(domain,request,EFI_SUCCESS);
		return EFI_SUCCESS;
	}
	int error=0;
	socklen_t length=sizeof(error);
	socket_buffer value={.address=(uintn_t)&error,.length=sizeof(error)};
	int r=socket_getsockopt(child->sock,SOL_SOCKET,SO_ERROR,&value,&length);
	if(r&&r!=EAGAIN)goto failed;
	if(error){
		child->connecting=false;
		efi_net_request_complete(domain,request,efi_net_errno(error));
		return EFI_SUCCESS;
	}
	if(child->sock->state==SOCKET_DISCONNECTING)goto failed;
	request->retry=true;
	return EFI_SUCCESS;
failed:
	child->connecting=false;
	efi_net_request_complete(domain,request,EFI_DEVICE_ERROR);
	return EFI_SUCCESS;
}

static efi_status tcp4_connect(efi_domain*domain,efi_net_child*child,const uint64_t*args){
	if(!child->configured||child->closed)return EFI_NOT_STARTED;
	if(child->passive||child->connecting||efi_net_request_pending(&child->connect_queue))
		return EFI_ACCESS_DENIED;
	efi_tcp4_connection_token token;
	efi_status status=tcp4_read(domain,&token,args[1],sizeof(token));
	if(status!=EFI_SUCCESS||!token.completion_token.event)return EFI_INVALID_PARAMETER;
	if(!child->remote_address||!child->remote_port)return EFI_INVALID_PARAMETER;
	if((status=efi_net_request_begin(domain,&child->connect_queue,EFI_NET_REQUEST_CONNECT,
		args[1],0,0,0))!=EFI_SUCCESS)return status;
	socket_address address;
	tcp4_sockaddr(child->remote_address,child->remote_port,&address);
	child->connecting=true;
	int r=socket_connect(child->sock,&address,SOCK_NONBLOCK);
	if(r&&r!=EINPROGRESS&&r!=EALREADY&&r!=EISCONN){
		child->connecting=false;
		efi_net_request_complete(domain,efi_net_request_head(&child->connect_queue),
			efi_net_errno(r));
		return EFI_SUCCESS;
	}
	(void)tcp4_connect_try(domain,child);
	return EFI_SUCCESS;
}

static efi_status tcp4_accept_try(efi_domain*domain,efi_net_child*child){
	efi_net_request*request=efi_net_request_head(&child->accept_queue);
	if(!request)return EFI_SUCCESS;
	struct file*accepted=NULL;
	socket_address peer;
	int r=socket_accept(child->sock,SOCK_NONBLOCK|SOCK_CLOEXEC,&peer,&accepted);
	if(r==EAGAIN||r==EINTR){
		request->retry=true;
		return EFI_NOT_READY;
	}
	efi_status status;
	uintn_t handle=0;
	if(r)status=efi_net_errno(r);
	else{
		const struct sockaddr_in*address=(const void*)peer.data;
		bool valid=peer.length>=sizeof(*address)&&address->sin_family==AF_INET;
		uint32_t remote=valid?address->sin_addr.s_addr:0;
		uint16_t remote_port=valid?ntohs(address->sin_port):0;
		status=efi_net_tcp_add_child(
			domain,child->nic,accepted,child->owner,remote,remote_port,&handle
		);
		if(status!=EFI_SUCCESS)file_unref(accepted);
		else if(mm_copy_to_user(domain->mm,request->token+
			offsetof(efi_tcp4_listen_token,new_child_handle),&handle,sizeof(handle))){
			(void)efi_net_destroy_child(domain,child->nic,handle);
			status=EFI_INVALID_PARAMETER;
		}
	}
	efi_net_request_complete(domain,request,status);
	return EFI_SUCCESS;
}

static efi_status tcp4_accept(efi_domain*domain,efi_net_child*child,const uint64_t*args){
	if(!child->configured||child->closed)return EFI_NOT_STARTED;
	if(!child->passive)return EFI_ACCESS_DENIED;
	efi_tcp4_listen_token token;
	efi_status status=tcp4_read(domain,&token,args[1],sizeof(token));
	if(status!=EFI_SUCCESS||!token.completion_token.event)return EFI_INVALID_PARAMETER;
	if((status=efi_net_request_begin(domain,&child->accept_queue,EFI_NET_REQUEST_ACCEPT,
		args[1],0,0,0))!=EFI_SUCCESS)return status;
	status=tcp4_accept_try(domain,child);
	return status==EFI_NOT_READY?EFI_SUCCESS:status;
}

static efi_status tcp4_fragments(
	efi_domain*domain,uintn_t table,uint32_t count,size_t total,void*buffer
){
	if(!count||count>EFI_NET_FRAGMENT_MAX||total>EFI_NET_IO_MAX)
		return EFI_INVALID_PARAMETER;
	size_t offset=0;
	for(uint32_t i=0;i<count;i++){
		efi_tcp4_fragment_data fragment;
		efi_status status=tcp4_read(domain,&fragment,table+i*sizeof(fragment),sizeof(fragment));
		if(status!=EFI_SUCCESS)return status;
		if(fragment.fragment_length>total-offset)return EFI_INVALID_PARAMETER;
		if((status=tcp4_read(domain,(uint8_t*)buffer+offset,
			(uintn_t)fragment.fragment_buffer,fragment.fragment_length))!=EFI_SUCCESS)
			return status;
		offset+=fragment.fragment_length;
	}
	return offset==total?EFI_SUCCESS:EFI_INVALID_PARAMETER;
}

static efi_status tcp4_tx_try(efi_domain*domain,efi_net_child*child){
	efi_net_request*request=efi_net_request_head(&child->tx_queue);
	if(!request)return EFI_SUCCESS;
	if(!child->sock){
		efi_net_request_complete(domain,request,EFI_DEVICE_ERROR);
		return EFI_SUCCESS;
	}
	if(request->offset>=request->length){
		efi_net_request_complete(domain,request,EFI_SUCCESS);
		return EFI_SUCCESS;
	}
	size_t written=0;
	int flags=MSG_DONTWAIT|MSG_NOSIGNAL|(int)request->flags;
	socket_iovec iov={
		.base=(uintn_t)request->scratch+request->offset,
		.length=request->length-request->offset,
	};
	socket_message message={
		.iov=&iov,
		.iov_count=1,
		.length=iov.length,
		.flags=flags,
	};
	int r=socket_sendmsg(child->sock,&message,&written);
	if(r==EAGAIN||r==EINTR){
		request->retry=true;
		return EFI_NOT_READY;
	}
	request->retry=false;
	if(r){efi_net_request_complete(domain,request,efi_net_errno(r));return EFI_SUCCESS;}
	if(!written){
		efi_net_request_complete(domain,request,EFI_DEVICE_ERROR);
		return EFI_SUCCESS;
	}
	request->offset+=written;
	if(request->offset>=request->length)efi_net_request_complete(domain,request,EFI_SUCCESS);
	return EFI_SUCCESS;
}

static efi_status tcp4_transmit(efi_domain*domain,efi_net_child*child,const uint64_t*args){
	if(!child->configured||child->closed)return EFI_NOT_STARTED;
	if(child->passive)return EFI_ACCESS_DENIED;
	efi_tcp4_io_token token;
	efi_status status=tcp4_read(domain,&token,args[1],sizeof(token));
	if(status!=EFI_SUCCESS||!token.completion_token.event||!token.packet.tx_data)
		return EFI_INVALID_PARAMETER;
	efi_tcp4_transmit_data tx;
	status=tcp4_read(domain,&tx,(uintn_t)token.packet.tx_data,sizeof(tx));
	if(status!=EFI_SUCCESS||!tx.fragment_count||tx.fragment_count>EFI_NET_FRAGMENT_MAX||
		!tx.data_length||tx.data_length>EFI_NET_IO_MAX)return EFI_INVALID_PARAMETER;
	void*buffer=malloc(tx.data_length);
	if(!buffer)return EFI_OUT_OF_RESOURCES;
	status=tcp4_fragments(domain,
		(uintn_t)token.packet.tx_data+offsetof(efi_tcp4_transmit_data,fragment_table),
		tx.fragment_count,tx.data_length,buffer);
	if(status!=EFI_SUCCESS){
		free(buffer);
		return EFI_INVALID_PARAMETER;
	}
	if((status=efi_net_request_begin(domain,&child->tx_queue,EFI_NET_REQUEST_TRANSMIT,
		args[1],(uintn_t)token.packet.tx_data,0,tx.data_length))!=EFI_SUCCESS){
		free(buffer);
		return status;
	}
	efi_net_request*request=efi_net_request_head(&child->tx_queue);
	request->scratch=buffer;
	request->scratch_length=tx.data_length;
	request->flags=tx.push?0:MSG_MORE;
	status=tcp4_tx_try(domain,child);
	return status==EFI_NOT_READY?EFI_SUCCESS:status;
}

static void tcp4_rx_result(efi_domain*domain,efi_net_request*request,efi_status status,
	uint32_t length,uint32_t count){
	uint8_t urgent=0;
	efi_status output=EFI_SUCCESS;
	if(tcp4_write(domain,request->data+offsetof(efi_tcp4_receive_data,urgent_flag),
		&urgent,sizeof(urgent))!=EFI_SUCCESS)
		output=EFI_INVALID_PARAMETER;
	if(tcp4_write(domain,request->data+offsetof(efi_tcp4_receive_data,data_length),
		&length,sizeof(length))!=EFI_SUCCESS)
		output=EFI_INVALID_PARAMETER;
	if(tcp4_write(domain,request->data+offsetof(efi_tcp4_receive_data,fragment_count),
		&count,sizeof(count))!=EFI_SUCCESS)
		output=EFI_INVALID_PARAMETER;
	if(output!=EFI_SUCCESS)status=output;
	efi_net_request_complete(domain,request,status);
}

static efi_status tcp4_rx_try(efi_domain*domain,efi_net_child*child){
	efi_net_request*request=efi_net_request_head(&child->rx_queue);
	if(!request)return EFI_SUCCESS;
	efi_tcp4_receive_data rx;
	efi_status status=tcp4_read(domain,&rx,request->data,sizeof(rx));
	if(status!=EFI_SUCCESS||!rx.fragment_count||rx.fragment_count>EFI_NET_FRAGMENT_MAX)
		goto invalid;
	size_t capacity=0;
	for(uint32_t i=0;i<rx.fragment_count;i++){
		efi_tcp4_fragment_data fragment;
		uintn_t entry=request->data+offsetof(efi_tcp4_receive_data,fragment_table)+
			i*sizeof(fragment);
		if((status=tcp4_read(domain,&fragment,entry,sizeof(fragment)))!=EFI_SUCCESS)
			goto invalid;
		if(fragment.fragment_length>SIZE_MAX-capacity)goto invalid;
		capacity+=fragment.fragment_length;
	}
	if(!capacity)goto invalid;
	size_t want=MIN(capacity,(size_t)EFI_NET_IO_MAX);
	if(!request->scratch||request->scratch_length<want){
		void*scratch=realloc(request->scratch,want);
		if(!scratch){
			tcp4_rx_result(domain,request,EFI_OUT_OF_RESOURCES,0,0);
			return EFI_SUCCESS;
		}
		request->scratch=scratch;
		request->scratch_length=want;
	}
	size_t read=0;
	int r=file_read(child->file,request->scratch,want,&read);
	if(r==EAGAIN||r==EINTR){
		request->retry=true;
		return EFI_NOT_READY;
	}
	if(r){
		tcp4_rx_result(domain,request,efi_net_errno(r),0,0);
		return EFI_SUCCESS;
	}
	if(!read){
		tcp4_rx_result(domain,request,EFI_CONNECTION_FIN,0,0);
		return EFI_SUCCESS;
	}
	size_t offset=0;
	uint32_t used_count=0;
	for(uint32_t i=0;i<rx.fragment_count&&offset<read;i++){
		efi_tcp4_fragment_data fragment;
		uintn_t entry=request->data+offsetof(efi_tcp4_receive_data,fragment_table)+
			i*sizeof(fragment);
		if((status=tcp4_read(domain,&fragment,entry,sizeof(fragment)))!=EFI_SUCCESS)
			goto invalid;
		size_t copy=MIN((size_t)fragment.fragment_length,read-offset);
		uint32_t used=(uint32_t)copy;
		if(copy&&(status=tcp4_write(domain,(uintn_t)fragment.fragment_buffer,
			(uint8_t*)request->scratch+offset,copy))!=EFI_SUCCESS)goto invalid;
		if((status=tcp4_write(domain,entry+offsetof(efi_tcp4_fragment_data,fragment_length),
			&used,sizeof(used)))!=EFI_SUCCESS)goto invalid;
		if(copy)used_count++;
		offset+=copy;
	}
	tcp4_rx_result(domain,request,EFI_SUCCESS,(uint32_t)read,used_count);
	return EFI_SUCCESS;
invalid:
	if(status==EFI_SUCCESS)status=EFI_INVALID_PARAMETER;
	tcp4_rx_result(domain,request,status,0,0);
	return EFI_SUCCESS;
}

static efi_status tcp4_receive(efi_domain*domain,efi_net_child*child,const uint64_t*args){
	if(!child->configured||child->closed)return EFI_NOT_STARTED;
	if(child->passive)return EFI_ACCESS_DENIED;
	efi_tcp4_io_token token;
	efi_status status=tcp4_read(domain,&token,args[1],sizeof(token));
	if(status!=EFI_SUCCESS||!token.completion_token.event||!token.packet.rx_data)
		return EFI_INVALID_PARAMETER;
	if((status=efi_net_request_begin(domain,&child->rx_queue,EFI_NET_REQUEST_RECEIVE,
		args[1],(uintn_t)token.packet.rx_data,0,0))!=EFI_SUCCESS)return status;
	status=tcp4_rx_try(domain,child);
	return status==EFI_NOT_READY?EFI_SUCCESS:status;
}

static efi_status tcp4_cancel(efi_domain*domain,efi_net_child*child,const uint64_t*args){
	efi_net_request_queue*queues[]={
		&child->rx_queue,&child->tx_queue,&child->connect_queue,
		&child->accept_queue,&child->close_queue,
	};
	if(!args[1]){
		tcp4_abort(domain,child);
		child->connecting=false;
		return EFI_SUCCESS;
	}
	for(size_t q=0;q<ARRAY_SIZE(queues);q++)
		for(list*l=list_first(queues[q]->pending);l;l=list_next(l)){
			container_val(request,l,efi_net_request,node);
			if(request->token!=(uintn_t)args[1])continue;
			efi_net_request_complete(domain,request,EFI_ABORTED);
			child->connecting=false;
			return EFI_SUCCESS;
		}
	return EFI_NOT_FOUND;
}

static efi_status tcp4_close(efi_domain*domain,efi_net_child*child,const uint64_t*args){
	if(!child->configured)return EFI_NOT_STARTED;
	efi_tcp4_close_token token;
	efi_status status=tcp4_read(domain,&token,args[1],sizeof(token));
	if(status!=EFI_SUCCESS||!token.completion_token.event)return EFI_INVALID_PARAMETER;
	tcp4_abort(domain,child);
	if((status=efi_net_request_begin(domain,&child->close_queue,EFI_NET_REQUEST_CLOSE,
		args[1],0,0,0))!=EFI_SUCCESS)return status;
	child->connecting=false;
	child->closed=true;
	if(child->sock)(void)socket_shutdown(child->sock,SHUT_RDWR);
	efi_net_request_complete(domain,efi_net_request_head(&child->close_queue),EFI_SUCCESS);
	return EFI_SUCCESS;
}

efi_status efi_net_tcp4(efi_domain*domain,efi_net_child*child,unsigned method,const uint64_t*args){
	if(child->kind!=EFI_NET_CHILD_TCP4||args[0]!=child->backing)return EFI_INVALID_PARAMETER;
	switch(method){
		case EFI_NET_TCP4_GET_MODE_DATA:return tcp4_mode(domain,child,args);
		case EFI_NET_TCP4_CONFIGURE:return tcp4_configure(domain,child,args);
		case EFI_NET_TCP4_ROUTES:return tcp4_routes_change(domain,child,args);
		case EFI_NET_TCP4_CONNECT:return tcp4_connect(domain,child,args);
		case EFI_NET_TCP4_ACCEPT:return tcp4_accept(domain,child,args);
		case EFI_NET_TCP4_TRANSMIT:return tcp4_transmit(domain,child,args);
		case EFI_NET_TCP4_RECEIVE:return tcp4_receive(domain,child,args);
		case EFI_NET_TCP4_CLOSE:return tcp4_close(domain,child,args);
		case EFI_NET_TCP4_CANCEL:return tcp4_cancel(domain,child,args);
		case EFI_NET_TCP4_POLL:
			if(efi_net_request_pending(&child->connect_queue))(void)tcp4_connect_try(domain,child);
			if(efi_net_request_pending(&child->accept_queue))(void)tcp4_accept_try(domain,child);
			if(efi_net_request_pending(&child->tx_queue))(void)tcp4_tx_try(domain,child);
			if(efi_net_request_pending(&child->rx_queue))(void)tcp4_rx_try(domain,child);
			return EFI_SUCCESS;
		default:return EFI_UNSUPPORTED;
	}
}

void efi_net_tcp4_pump(efi_net_child*child){
	efi_domain*domain=child->nic->state->domain;
	if(efi_net_request_pending(&child->connect_queue))
		(void)tcp4_connect_try(domain,child);
	while(efi_net_request_pending(&child->accept_queue)&&
		tcp4_accept_try(domain,child)==EFI_SUCCESS);
	while(efi_net_request_pending(&child->tx_queue)&&child->sock&&
		tcp4_tx_try(domain,child)==EFI_SUCCESS);
	while(efi_net_request_pending(&child->rx_queue)&&child->sock&&
		tcp4_rx_try(domain,child)==EFI_SUCCESS);
}
