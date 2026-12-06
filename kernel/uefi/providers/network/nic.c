/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"network-private.h"
#include <kernel/time/timer.h>
#include<kernel/core/log.h>

static void remember_nic_guard(efi_net_state*state,uintn_t backing){
	if(!state||!backing)return;
	uintn_t flags=spinlock_lock_irqsave(&state->teardown_guard_lock);
	if(!state->teardown_guards)goto done;
	for(size_t i=0;i<state->teardown_guard_count;i++)
		if(state->teardown_guards[i]==backing)goto done;
	if(state->teardown_guard_count<state->teardown_guard_limit)
		state->teardown_guards[state->teardown_guard_count++]=backing;
	else state->teardown_guard_overflow=true;
done:
	spinlock_unlock_irqrestore(&state->teardown_guard_lock,flags);
}

static void defer_nic_stubs(
	efi_domain*domain,efi_net_state*state,uintn_t backing
){
	if(!state||!state->stubs||!backing)return;
	(void)efi_protocol_defer_owned_free_many(
		domain,state->stubs,1,&backing,1
	);
}

typedef struct child_handle_output{
	efi_domain*domain;
	uintn_t address;
	uintn_t*handle;
}child_handle_output;

static efi_status emit_child_handle(uintn_t handle,void*context){
	child_handle_output*output=context;
	*output->handle=handle;
	if(output->address&&mm_copy_to_user(output->domain->mm,output->address,&handle,sizeof(handle)))
		return EFI_INVALID_PARAMETER;
	return EFI_SUCCESS;
}

static const efi_guid*child_guid(efi_net_child_kind kind){
	switch(kind){
		case EFI_NET_CHILD_IP4:return &gEfiIp4ProtocolGuid;
		case EFI_NET_CHILD_UDP4:return &gEfiUdp4ProtocolGuid;
		case EFI_NET_CHILD_TCP4:return &gEfiTcp4ProtocolGuid;
		case EFI_NET_CHILD_ARP:return &gEfiArpProtocolGuid;
		case EFI_NET_CHILD_DNS4:
			return &gEfiDns4ProtocolGuid;
		case EFI_NET_CHILD_MNP:
			return &gEfiManagedNetworkProtocolGuid;
		case EFI_NET_CHILD_DHCP4:
			return &gEfiDhcp4ProtocolGuid;
		}
	return NULL;
}

static const efi_guid*child_binding_guid(efi_net_child_kind kind){
	switch(kind){
		case EFI_NET_CHILD_IP4:return &gEfiIp4ServiceBindingProtocolGuid;
		case EFI_NET_CHILD_UDP4:return &gEfiUdp4ServiceBindingProtocolGuid;
		case EFI_NET_CHILD_TCP4:return &gEfiTcp4ServiceBindingProtocolGuid;
		case EFI_NET_CHILD_ARP:return &gEfiArpServiceBindingProtocolGuid;
		case EFI_NET_CHILD_DNS4:
			return &gEfiDns4ServiceBindingProtocolGuid;
		case EFI_NET_CHILD_MNP:
			return &gEfiManagedNetworkServiceBindingProtocolGuid;
		case EFI_NET_CHILD_DHCP4:
			return &gEfiDhcp4ServiceBindingProtocolGuid;
		}
	return NULL;
}


static void fill_child_protocol(efi_net_state*state,efi_net_child_kind kind,efi_net_child_pool*pool){
	switch(kind){
	case EFI_NET_CHILD_DHCP4:
		pool->dhcp4 = (efi_dhcp4_protocol){
			.get_mode_data = (void *)efi_net_stub(
				state, EFI_NET_DHCP4_GET_MODE_DATA),
			.configure = (void *)efi_net_stub(
				state, EFI_NET_DHCP4_CONFIGURE),
			.start = (void *)efi_net_stub(state,
						      EFI_NET_DHCP4_START),
			.renew_rebind = (void *)efi_net_stub(
				state, EFI_NET_DHCP4_RENEW_REBIND),
			.release = (void *)efi_net_stub(state,
							EFI_NET_DHCP4_RELEASE),
			.stop = (void *)efi_net_stub(state, EFI_NET_DHCP4_STOP),
			.build = (void *)efi_net_stub(state,
						      EFI_NET_DHCP4_BUILD),
			.transmit_receive = (void *)efi_net_stub(
				state, EFI_NET_DHCP4_TRANSMIT_RECEIVE),
			.parse = (void *)efi_net_stub(state,
						      EFI_NET_DHCP4_PARSE),
		};
		break;
	case EFI_NET_CHILD_MNP:
		pool->mnp = (efi_managed_network_protocol){
			.get_mode_data = (void *)efi_net_stub(
				state, EFI_NET_MNP_GET_MODE_DATA),
			.configure = (void *)efi_net_stub(
				state, EFI_NET_MNP_CONFIGURE),
			.mcast_ip_to_mac = (void *)efi_net_stub(
				state, EFI_NET_MNP_MCAST_IP_TO_MAC),
			.groups =
				(void *)efi_net_stub(state, EFI_NET_MNP_GROUPS),
			.transmit = (void *)efi_net_stub(state,
							 EFI_NET_MNP_TRANSMIT),
			.receive = (void *)efi_net_stub(state,
							EFI_NET_MNP_RECEIVE),
			.cancel =
				(void *)efi_net_stub(state, EFI_NET_MNP_CANCEL),
			.poll = (void *)efi_net_stub(state, EFI_NET_MNP_POLL),
		};
		break;
	case EFI_NET_CHILD_DNS4:
		pool->dns4 = (efi_dns4_protocol){
			.get_mode_data = (void *)efi_net_stub(
				state, EFI_NET_DNS4_GET_MODE_DATA),
			.configure = (void *)efi_net_stub(
				state, EFI_NET_DNS4_CONFIGURE),
			.host_name_to_ip = (void *)efi_net_stub(
				state, EFI_NET_DNS4_HOST_NAME_TO_IP),
			.ip_to_host_name = (void *)efi_net_stub(
				state, EFI_NET_DNS4_IP_TO_HOST_NAME),
			.general_lookup = (void *)efi_net_stub(
				state, EFI_NET_DNS4_GENERAL_LOOKUP),
			.update_dns_cache = (void *)efi_net_stub(
				state, EFI_NET_DNS4_UPDATE_CACHE),
			.poll = (void *)efi_net_stub(state, EFI_NET_DNS4_POLL),
			.cancel = (void *)efi_net_stub(state,
						       EFI_NET_DNS4_CANCEL),
		};
		break;
	case EFI_NET_CHILD_IP4:
		pool->ip4 = (efi_ip4_protocol) {
			.get_mode_data = (void *)efi_net_stub(
				state, EFI_NET_IP4_GET_MODE_DATA),
			.configure = (void *)efi_net_stub(
				state, EFI_NET_IP4_CONFIGURE),
			.groups =
				(void *)efi_net_stub(state, EFI_NET_IP4_GROUPS),
			.routes =
				(void *)efi_net_stub(state, EFI_NET_IP4_ROUTES),
			.transmit = (void *)efi_net_stub(state,
							 EFI_NET_IP4_TRANSMIT),
			.receive = (void *)efi_net_stub(state,
							EFI_NET_IP4_RECEIVE),
			.cancel =
				(void *)efi_net_stub(state, EFI_NET_IP4_CANCEL),
			.poll = (void *)efi_net_stub(state, EFI_NET_IP4_POLL),
		};
		break;
	case EFI_NET_CHILD_UDP4:
		pool->udp4 = (efi_udp4_protocol){
			.get_mode_data = (void *)efi_net_stub(
				state, EFI_NET_UDP4_GET_MODE_DATA),
			.configure = (void *)efi_net_stub(
				state, EFI_NET_UDP4_CONFIGURE),
			.groups = (void *)efi_net_stub(state,
						       EFI_NET_UDP4_GROUPS),
			.routes = (void *)efi_net_stub(state,
						       EFI_NET_UDP4_ROUTES),
			.transmit = (void *)efi_net_stub(state,
							 EFI_NET_UDP4_TRANSMIT),
			.receive = (void *)efi_net_stub(state,
							EFI_NET_UDP4_RECEIVE),
			.cancel = (void *)efi_net_stub(state,
						       EFI_NET_UDP4_CANCEL),
			.poll = (void *)efi_net_stub(state, EFI_NET_UDP4_POLL),
		};
		break;
	case EFI_NET_CHILD_TCP4:
		pool->tcp4 = (efi_tcp4_protocol){
			.get_mode_data = (void *)efi_net_stub(
				state, EFI_NET_TCP4_GET_MODE_DATA),
			.configure = (void *)efi_net_stub(
				state, EFI_NET_TCP4_CONFIGURE),
			.routes = (void *)efi_net_stub(state,
						       EFI_NET_TCP4_ROUTES),
			.connect = (void *)efi_net_stub(state,
							EFI_NET_TCP4_CONNECT),
			.accept = (void *)efi_net_stub(state,
						       EFI_NET_TCP4_ACCEPT),
			.transmit = (void *)efi_net_stub(state,
							 EFI_NET_TCP4_TRANSMIT),
			.receive = (void *)efi_net_stub(state,
							EFI_NET_TCP4_RECEIVE),
			.close =
				(void *)efi_net_stub(state, EFI_NET_TCP4_CLOSE),
			.cancel = (void *)efi_net_stub(state,
						       EFI_NET_TCP4_CANCEL),
			.poll = (void *)efi_net_stub(state, EFI_NET_TCP4_POLL),
		};
		break;
	case EFI_NET_CHILD_ARP:
		pool->arp = (efi_arp_protocol){
			.configure = (void *)efi_net_stub(
				state, EFI_NET_ARP_CONFIGURE),
			.add = (void *)efi_net_stub(state, EFI_NET_ARP_ADD),
			.find = (void *)efi_net_stub(state, EFI_NET_ARP_FIND),
			.delete =
				(void *)efi_net_stub(state, EFI_NET_ARP_DELETE),
			.flush = (void *)efi_net_stub(state, EFI_NET_ARP_FLUSH),
			.request = (void *)efi_net_stub(state,
							EFI_NET_ARP_REQUEST),
			.cancel =
				(void *)efi_net_stub(state, EFI_NET_ARP_CANCEL),
		};
		break;
	}
}

static efi_status add_child(
	efi_domain*domain,efi_net_nic*nic,efi_net_child_kind kind,task*owner,
	uintn_t guest_token, uintn_t requested_handle, uintn_t *handle, efi_net_child **output
){
	efi_net_child*child=zalloc(sizeof(*child));
	if(!child)return EFI_OUT_OF_RESOURCES;
	child->handle = requested_handle;
	__atomic_store_n(&child->refs,1,__ATOMIC_RELEASE);
	__atomic_add_fetch(&nic->refs,1,__ATOMIC_RELAXED);
	child->nic=nic;
	if(owner)child->owner=task_get(owner);
	child->kind=kind;
	child->rx_queue.state=nic->state;
	child->tx_queue.state=nic->state;
	child->connect_queue.state=nic->state;
	child->accept_queue.state=nic->state;
	child->close_queue.state=nic->state;
	efi_status status=efi_domain_allocate_owned(domain,efi_bs_data,1,VM_READ|VM_WRITE,&child->backing);
	if(status!=EFI_SUCCESS)goto fail;
	efi_net_child_pool pool={0};
	fill_child_protocol(nic->state,kind,&pool);
	if(mm_copy_to_user(domain->mm,child->backing,&pool,sizeof(pool))){
		status=EFI_INVALID_PARAMETER;
		goto fail;
	}
	child_handle_output emit={.domain=domain,.address=guest_token,.handle=&child->handle};
	status=efi_protocol_install_child(
		domain,nic->handle,child_binding_guid(kind),nic->handle,
		&child->handle,child_guid(kind),child->backing,emit_child_handle,&emit
	);
	if(status!=EFI_SUCCESS)goto fail;
	list_obj_add(&nic->children,&child->node);
	if(handle)*handle=child->handle;
	*output=child;
	return EFI_SUCCESS;
fail:
	if(child->backing)(void)efi_protocol_free_owned_guarded(domain,child->backing,1);
	if(child->owner)task_put(child->owner);
	free(child);
	efi_net_nic_put(domain,nic->state,nic);
	return status;
}

efi_status efi_net_create_child(efi_domain*domain,efi_net_nic*nic,efi_net_child_kind kind,uint64_t address){
	uintn_t token=0;
	if(!address||address>UINTN_MAX||
		!efi_provider_user_range(domain->mm,(uintn_t)address,sizeof(token),VM_READ|VM_WRITE))
		return EFI_INVALID_PARAMETER;
	if(mm_copy_from_user(domain->mm,&token,(uintn_t)address,sizeof(token)))return EFI_INVALID_PARAMETER;
	efi_net_child*child=NULL;
	return add_child(domain, nic, kind, task_current(), (uintn_t)address, token, NULL, &child);
}

efi_status efi_net_tcp_add_child(
	efi_domain*domain,efi_net_nic*nic,struct file*file,task*owner,
	uint32_t remote_address,uint16_t remote_port,uintn_t*handle
){
	efi_net_child*child=NULL;
	efi_status status = add_child(domain, nic, EFI_NET_CHILD_TCP4, owner, 0, 0, handle, &child);
	if(status!=EFI_SUCCESS)return status;
	child->file=file;
	child->sock=socket_from_file(file);
	child->configured=true;
	child->remote_address=remote_address;
	child->remote_port=remote_port;
	return EFI_SUCCESS;
}

efi_net_request*efi_net_request_head(efi_net_request_queue*queue){
	if(!queue||!queue->pending)return NULL;
	return container_of(list_first(queue->pending),efi_net_request,node);
}

bool efi_net_request_pending(efi_net_request_queue*queue){
	return queue&&queue->pending;
}

void efi_net_request_complete(efi_domain*domain,efi_net_request*request,efi_status status){
	if(!request)return;
	efi_net_request_queue*queue=request->queue;
	uintn_t token=request->token;
	efi_domain_event*event=request->event;
	if(request->published&&queue)
		list_obj_strip(&queue->pending,&request->node);
	request->queue=NULL;
	request->active=false;
	request->published=false;
	free(request->scratch);
	request->scratch=NULL;
	if(event){
		if(token)(void)mm_copy_to_user(domain->mm,token+sizeof(efi_event),&status,sizeof(status));
		if(efi_event_signal(domain,request->event_handle)!=EFI_SUCCESS)
			(void)efi_event_signal_pin(domain,request->event);
		efi_event_release(domain,event);
	}
	free(request);
}

void efi_net_request_abort_all(efi_domain*domain,efi_net_request_queue*queue,efi_status status){
	if(!queue)return;
	while(queue->pending)efi_net_request_complete(domain,efi_net_request_head(queue),status);
}

efi_status efi_net_request_begin(
	efi_domain*domain,efi_net_request_queue*queue,efi_net_request_kind kind,
	uintn_t token,uintn_t data,uintn_t buffer,size_t length,efi_net_request**created
){
	if(created)*created=NULL;
	if(!queue||!token)return EFI_INVALID_PARAMETER;
	if(!efi_provider_user_range(domain->mm,token,sizeof(efi_event)+sizeof(efi_status),VM_READ|VM_WRITE))
		return EFI_INVALID_PARAMETER;
	uintn_t handle=0;
	if(mm_copy_from_user(domain->mm,&handle,token,sizeof(handle)))return EFI_INVALID_PARAMETER;
	efi_domain_event*event=NULL;
	if(handle){
		efi_status status=efi_event_pin(domain,handle,&event);
		if(status!=EFI_SUCCESS)return status;
	}
	efi_net_request*request=zalloc(sizeof(*request));
	if(!request){
		if(event)efi_event_release(domain,event);
		return EFI_OUT_OF_RESOURCES;
	}
	request->active=true;
	request->kind=kind;
	request->token=token;
	request->data=data;
	request->buffer=buffer;
	request->length=length;
	request->event=event;
	request->event_handle=handle;
	request->queue=queue;
	if(created)*created=request;
	efi_net_request_hook hook=__atomic_load_n(&efi_net_request_begin_hook,__ATOMIC_ACQUIRE);
	if(hook)hook(request);
	return EFI_SUCCESS;
}

void efi_net_request_publish(efi_net_request*request){
	if(!request||request->published||!request->queue)return;
	request->published=true;
	list_obj_add(&request->queue->pending,&request->node);
	efi_net_wake(request->queue->state);
}

bool efi_net_request_retry(efi_net_request_queue*queue){
	if(!queue)return false;
	for(list*l=list_first(queue->pending);l;l=list_next(l)){
		container_val(request,l,efi_net_request,node);
		if(request->retry)return true;
	}
	return false;
}

efi_status efi_net_rx_alloc(
	efi_domain*domain,efi_net_child*child,size_t size,
	uintn_t*pool,uintn_t*signal
){
	efi_net_rx_buffer*buffer=zalloc(sizeof(*buffer));
	if(!buffer)return EFI_OUT_OF_RESOURCES;
#ifdef CONFIG_SELFTEST
	if(child->test_rx_failure==1){
		child->test_rx_failure=0;
		free(buffer);
		return EFI_OUT_OF_RESOURCES;
	}
#endif
	efi_status status=efi_event_create(domain,0,0,0,0,&buffer->event);
	if(status!=EFI_SUCCESS)goto fail;
	status=efi_event_pin(domain,buffer->event,&buffer->signal);
	if(status!=EFI_SUCCESS)goto fail;
#ifdef CONFIG_SELFTEST
	if(child->test_rx_failure==2){
		child->test_rx_failure=0;
		status=EFI_OUT_OF_RESOURCES;
		goto fail;
	}
#endif
	status=efi_domain_allocate_pool(domain,efi_bs_data,size,&buffer->pool);
	if(status!=EFI_SUCCESS)goto fail;
	list_obj_add(&child->rx_buffers,&buffer->node);
	if (child->kind == EFI_NET_CHILD_MNP) {
		child->nic->state->mnp_rx_count++;
		efi_net_wake(child->nic->state);
	}
	*pool=buffer->pool;
	*signal=buffer->event;
	return EFI_SUCCESS;
fail:
	if(buffer->signal)efi_event_release(domain,buffer->signal);
	if(buffer->event)(void)efi_event_close(domain,buffer->event);
	free(buffer);
	return status;
}

void efi_net_rx_recycle(efi_domain*domain,efi_net_child*child){
	for(list*l=list_first(child->rx_buffers);l;){
		container_val(buffer,l,efi_net_rx_buffer,node);
		l=list_next(l);
		if(!buffer->signal||!__atomic_load_n(&buffer->signal->signaled,__ATOMIC_ACQUIRE))
			continue;
		list_obj_strip(&child->rx_buffers,&buffer->node);
		if (child->kind == EFI_NET_CHILD_MNP)
			child->nic->state->mnp_rx_count--;
		(void)efi_domain_free_pool(domain,buffer->pool);
		(void)efi_event_close(domain,buffer->event);
		efi_event_release(domain,buffer->signal);
		free(buffer);
	}
}

void efi_net_rx_discard(efi_domain*domain,efi_net_child*child,uintn_t pool){
	for(list*l=list_first(child->rx_buffers);l;l=list_next(l)){
		container_val(buffer,l,efi_net_rx_buffer,node);
		if(buffer->pool!=pool)continue;
		list_obj_strip(&child->rx_buffers,&buffer->node);
		if (child->kind == EFI_NET_CHILD_MNP)
			child->nic->state->mnp_rx_count--;
		(void)efi_domain_free_pool(domain,buffer->pool);
		(void)efi_event_close(domain,buffer->event);
		efi_event_release(domain,buffer->signal);
		free(buffer);
		return;
	}
}

void efi_net_rx_clear(efi_domain*domain,efi_net_child*child){
	while(child->rx_buffers){
		container_val(buffer,list_first(child->rx_buffers),efi_net_rx_buffer,node);
		list_obj_strip(&child->rx_buffers,&buffer->node);
		if (child->kind == EFI_NET_CHILD_MNP)
			child->nic->state->mnp_rx_count--;
		(void)efi_domain_free_pool(domain,buffer->pool);
		(void)efi_event_close(domain,buffer->event);
		efi_event_release(domain,buffer->signal);
		free(buffer);
	}
}

void efi_net_mnp_orphans_recycle(efi_domain *domain, efi_net_state *state,
				 bool force)
{
	for (list *entry = list_first(state->mnp_orphans); entry;) {
		container_val(buffer, entry, efi_net_rx_buffer, node);
		entry = list_next(entry);
		if (!force && !__atomic_load_n(&buffer->signal->signaled,
					      __ATOMIC_ACQUIRE))
			continue;
		list_obj_strip(&state->mnp_orphans, &buffer->node);
		state->mnp_rx_count--;
		(void)efi_domain_free_pool(domain, buffer->pool);
		(void)efi_event_close(domain, buffer->event);
		efi_event_release(domain, buffer->signal);
		free(buffer);
	}
}

size_t efi_net_mnp_delivered_count(efi_net_state*state){
	return state?state->mnp_rx_count:0;
}

efi_status efi_net_mnp_deliver(
	efi_domain*domain,efi_net_child*child,size_t size,uintn_t*pool,
	uintn_t*event
){
	if(efi_net_mnp_delivered_count(child->nic->state)>=EFI_NET_RX_SLOTS)
		return EFI_NOT_READY;
	return efi_net_rx_alloc(domain,child,size,pool,event);
}

void efi_net_config_cleanup(efi_domain*domain,efi_net_nic*nic){
	(void)domain;
	for(size_t i=0;i<nic->manual_count;i++)if(nic->manual_address[i])
		(void)ipv4_address_delete_owned(nic->dev,nic->manual_address[i],nic->backing);
	for(size_t i=0;i<nic->gateway_count;i++){
		uint32_t destination,netmask,gateway;
		memcpy(&destination,nic->gateway[i].subnet_address.Addr,sizeof(destination));
		memcpy(&netmask,nic->gateway[i].subnet_mask.Addr,sizeof(netmask));
		memcpy(&gateway,nic->gateway[i].gateway_address.Addr,sizeof(gateway));
		ipv4_route_info route={
			.ifindex=nic->ifindex,
			.destination=destination,
			.netmask=netmask,
			.gateway=gateway,
			.flags=RTF_UP|RTF_GATEWAY,
		};
		(void)ipv4_route_delete_owned(&route,nic->backing);
	}
	nic->manual_count=0;
	nic->gateway_count=0;
}

efi_status efi_net_route_change(efi_net_child*child,const ipv4_route_info*route,bool remove){
	efi_ip4_route_table entry;
	memcpy(entry.subnet_address.Addr,&route->destination,4);
	memcpy(entry.subnet_mask.Addr,&route->netmask,4);
	memcpy(entry.gateway_address.Addr,&route->gateway,4);
	size_t index=0;
	while(index<child->route_count&&memcmp(&child->route[index],&entry,sizeof(entry)))index++;
	if(!remove&&index==child->route_count&&child->route_count==ARRAY_SIZE(child->route))
		return EFI_OUT_OF_RESOURCES;
	int r;
	if(remove)r=ipv4_route_delete_owned(route,child->backing);
	else r=ipv4_route_add_owned(route,child->backing);
	if(r)return efi_net_errno(r);
	if(remove&&index<child->route_count){
		child->route_count--;
		memmove(&child->route[index],&child->route[index+1],
			(child->route_count-index)*sizeof(entry));
	}else if(!remove&&index==child->route_count)child->route[child->route_count++]=entry;
	return EFI_SUCCESS;
}

static void child_routes_clear(efi_net_child*child){
	for(size_t i=0;i<child->route_count;i++){
		ipv4_route_info route={
			.ifindex=child->nic->ifindex,
			.destination=0,
			.netmask=0,
			.gateway=0,
			.flags=RTF_UP,
		};
		memcpy(&route.destination,child->route[i].subnet_address.Addr,sizeof(route.destination));
		memcpy(&route.netmask,child->route[i].subnet_mask.Addr,sizeof(route.netmask));
		memcpy(&route.gateway,child->route[i].gateway_address.Addr,sizeof(route.gateway));
		if(route.gateway)route.flags|=RTF_GATEWAY;
		(void)ipv4_route_delete_owned(&route,child->backing);
	}
	child->route_count=0;
}

efi_status efi_net_route_snapshot(
	efi_net_nic*nic,efi_ip4_route_table*out,size_t capacity,size_t*written,size_t*total
){
	if(written)*written=0;
	if(total)*total=0;
	if(capacity&&!out)return EFI_INVALID_PARAMETER;
#ifdef CONFIG_SELFTEST
	if(out&&nic->test_route_fill)nic->test_route_fill(nic,out,capacity);
#endif
	size_t used=0,count=0,filled=0,all=0;
	size_t limit=IPV4_ADDRESS_MAX+IPV4_ROUTE_MAX;
	ipv4_route_info*routes=malloc(limit*sizeof(*routes));
	if(!routes)return EFI_OUT_OF_RESOURCES;
	if(ipv4_route_snapshot(routes,limit,&filled,&all)){
		free(routes);
		return EFI_DEVICE_ERROR;
	}
	if(filled!=all){
		free(routes);
		return EFI_BUFFER_TOO_SMALL;
	}
	for(size_t i=0;i<filled;i++){
		if(routes[i].ifindex!=nic->ifindex)continue;
		if(out&&used<capacity){
			memcpy(out[used].subnet_address.Addr,&routes[i].destination,sizeof(uint32_t));
			memcpy(out[used].subnet_mask.Addr,&routes[i].netmask,sizeof(uint32_t));
			memcpy(out[used].gateway_address.Addr,&routes[i].gateway,sizeof(uint32_t));
			used++;
		}
		count++;
	}
	free(routes);
	if(written)*written=used;
	if(total)*total=count;
#ifdef CONFIG_SELFTEST
	if(!out&&nic->test_route_resize){
		void(*resize)(efi_net_nic*)=nic->test_route_resize;
		nic->test_route_resize=NULL;
		resize(nic);
	}
#endif
	return count>capacity?EFI_BUFFER_TOO_SMALL:EFI_SUCCESS;
}

size_t efi_net_route_list(efi_net_nic*nic,efi_ip4_route_table*out,size_t capacity){
	size_t written=0,total=0;
	efi_status status=efi_net_route_snapshot(nic,out,capacity,&written,&total);
	if(status!=EFI_SUCCESS&&status!=EFI_BUFFER_TOO_SMALL)return 0;
	return out?written:total;
}

efi_status efi_net_route_pool(efi_domain*domain,efi_net_nic*nic,uintn_t*pool,size_t*count){
	size_t capacity=0;
	*pool=0;*count=0;
	efi_status status=efi_net_route_snapshot(nic,NULL,0,NULL,&capacity);
	if(status!=EFI_SUCCESS&&status!=EFI_BUFFER_TOO_SMALL)return status;
	if(capacity){
		status=efi_domain_allocate_pool(domain,efi_bs_data,capacity*sizeof(efi_ip4_route_table),pool);
		if(status!=EFI_SUCCESS)return status;
	}
	status=efi_net_route_snapshot(nic,*pool?(void*)mm_phys_to_virt(*pool):NULL,capacity,count,NULL);
	if(status!=EFI_SUCCESS||!*count){
		if(*pool)(void)efi_domain_free_pool(domain,*pool);
		*pool=0;*count=0;
	}
	return status;
}

efi_status efi_net_test_route_snapshot(
	efi_net_nic*nic,efi_ip4_route_table*out,size_t capacity
){
	if(!nic||!out||!capacity)return EFI_INVALID_PARAMETER;
	size_t count=efi_net_route_list(nic,out,capacity);
	return count?EFI_SUCCESS:EFI_DEVICE_ERROR;
}

efi_net_child*efi_net_child_get(efi_net_state*state,uintn_t address){
	mutex_lock_uninterruptible(&state->lock);
	efi_net_child*child=NULL;
	for(list*l=list_first(state->nics);l;l=list_next(l)){
		container_val(nic,l,efi_net_nic,node);
		for(list*c=list_first(nic->children);c;c=list_next(c)){
			container_val(candidate,c,efi_net_child,node);
			if(candidate->backing==address)child=candidate;
		}
	}
	if(child){
		__atomic_add_fetch(&child->refs,1,__ATOMIC_RELAXED);
		__atomic_add_fetch(&child->nic->refs,1,__ATOMIC_RELAXED);
	}
	mutex_unlock(&state->lock);
	return child;
}

static void child_abort(efi_domain*domain,efi_net_child*child){
	if (child->kind == EFI_NET_CHILD_DHCP4)
		efi_net_dhcp4_abort(domain, child);
	efi_net_request_abort_all(domain,&child->rx_queue,EFI_ABORTED);
	efi_net_request_abort_all(domain,&child->tx_queue,EFI_ABORTED);
	efi_net_request_abort_all(domain,&child->connect_queue,EFI_ABORTED);
	efi_net_request_abort_all(domain,&child->accept_queue,EFI_ABORTED);
	efi_net_request_abort_all(domain,&child->close_queue,EFI_ABORTED);
	if(child->arp_event){
		(void)efi_event_signal_pin(domain,child->arp_event);
		efi_event_release(domain,child->arp_event);
		child->arp_event=NULL;
		child->arp_event_handle=0;
		child->arp_pending=false;
	}
}

static efi_net_nic_removal_hook nic_removal_hook;
static void*nic_removal_hook_data;

void efi_net_test_set_nic_removal_hook(efi_net_nic_removal_hook hook,void*data){
	if(!hook){
		__atomic_store_n(&nic_removal_hook,NULL,__ATOMIC_RELEASE);
		__atomic_store_n(&nic_removal_hook_data,NULL,__ATOMIC_RELAXED);
		return;
	}
	__atomic_store_n(&nic_removal_hook_data,data,__ATOMIC_RELAXED);
	__atomic_store_n(&nic_removal_hook,hook,__ATOMIC_RELEASE);
}

void efi_net_child_put(efi_domain*domain,efi_net_state*state,efi_net_child*child){
	if(!child)return;
	efi_net_nic*nic=child->nic;
	bool destroy=__atomic_sub_fetch(&child->refs,1,__ATOMIC_RELEASE)==0;
	if(destroy){
		child_abort(domain,child);
		efi_net_rx_clear(domain,child);
		child_routes_clear(child);
		if(child->file){
			if(child->sock)(void)socket_shutdown(child->sock,SHUT_RDWR);
			file_unref(child->file);
		}
		if(child->arp_event)efi_event_release(domain,child->arp_event);
		if(child->backing){
			efi_status backing_status=efi_protocol_free_owned_guarded(
				domain,child->backing,1
			);
			if(backing_status!=EFI_SUCCESS&&backing_status!=EFI_NOT_FOUND){
				remember_nic_guard(state,child->backing);
				defer_nic_stubs(domain,state,child->backing);
			}
		}
		if(child->owner)task_put(child->owner);
		free(child);
	}
	efi_net_nic_put(domain,state,nic);
}

bool efi_net_capable(efi_net_state*state,uint32_t capability){
	/* usersns: global; UEFI network state is host firmware state. */
	return state&&state->owner&&task_capable(state->owner,capability);
}

void efi_net_children_abort(efi_domain*domain,efi_net_nic*nic,task*owner){
	for(list*l=list_first(nic->children);l;l=list_next(l)){
		container_val(child,l,efi_net_child,node);
		if(child->owner!=owner)continue;
		child_abort(domain,child);
	}
}

void efi_net_children_clear(efi_domain*domain,efi_net_nic*nic){
	while(nic->children){
		container_val(child,list_first(nic->children),efi_net_child,node);
		child_abort(domain,child);
		if (child->kind == EFI_NET_CHILD_MNP) {
			while (child->rx_buffers) {
				list *entry = list_first(child->rx_buffers);
				list_obj_strip(&child->rx_buffers, entry);
				list_obj_add(&nic->state->mnp_orphans, entry);
			}
			if (!nic->state->quiescing)
				efi_net_wake(nic->state);
		}
		list_obj_strip(&nic->children,&child->node);
		efi_protocol_binding binding = {*child_guid(child->kind), child->backing};

		efi_status binding_status=efi_protocol_remove_binding_guarded(
			domain,child->handle,&binding,child->backing,1
		);
		if(binding_status!=EFI_SUCCESS){
			remember_nic_guard(nic->state,child->backing);
		}
		(void)efi_protocol_close(domain, nic->handle, child_binding_guid(child->kind),
					 nic->handle, child->handle);
		efi_net_child_put(domain,nic->state,child);
	}
}

efi_status efi_net_destroy_child(efi_domain*domain,efi_net_nic*nic,uint64_t handle){
	if(!domain||!nic||!handle||handle>UINTN_MAX)return EFI_INVALID_PARAMETER;
	if(!efi_protocol_handle_valid(domain,(uintn_t)handle))return EFI_INVALID_PARAMETER;
	for(list*l=list_first(nic->children);l;l=list_next(l)){
		container_val(child,l,efi_net_child,node);
		if(child->handle!=(uintn_t)handle)continue;
		if (child->kind == EFI_NET_CHILD_MNP) {
			efi_net_rx_recycle(domain, child);
			if (child->rx_buffers)
				return EFI_ACCESS_DENIED;
		}
		efi_protocol_binding binding={*child_guid(child->kind),child->backing};
		efi_status status=efi_protocol_uninstall_many_guarded(
			domain,child->handle,&binding,1,child->backing,1
		);
		if(status!=EFI_SUCCESS)return status;
		(void)efi_protocol_close(
			domain,nic->handle,child_binding_guid(child->kind),
			nic->handle,child->handle
		);
		child_abort(domain,child);
		list_obj_strip(&nic->children,&child->node);
		efi_net_child_put(domain,nic->state,child);
		return EFI_SUCCESS;
	}
	return EFI_UNSUPPORTED;
}

void efi_net_nic_destroy(efi_domain*domain,efi_net_state*state,efi_net_nic*nic){
	efi_net_nic_removal_hook hook=__atomic_load_n(&nic_removal_hook,__ATOMIC_ACQUIRE);
	if(hook)hook(__atomic_load_n(&nic_removal_hook_data,__ATOMIC_RELAXED),nic);
	__atomic_store_n(&nic->dying,true,__ATOMIC_RELEASE);
	efi_net_children_clear(domain,nic);
	efi_net_nic_put(domain,state,nic);
}

void efi_net_nic_put(efi_domain*domain,efi_net_state*state,efi_net_nic*nic){
	if(!nic)return;
	if(__atomic_sub_fetch(&nic->refs,1,__ATOMIC_RELEASE))return;
	efi_net_vlan_cleanup(nic);
	efi_net_config_cleanup(domain,nic);
	for(size_t i=0;i<efi_ip4_config2_data_type_maximum;i++){
		efi_net_notify*notify=&nic->notify[i];
		if(notify->event)efi_event_release(domain,notify->event);
		notify->event=NULL;
	}
	for(size_t i=0;i<efi_ip6_config_maximum;i++){
		list*l;
		while((l=list_first(nic->ip6_notify[i]))){
			container_val(notify,l,efi_net_ip6_notify,node);
			list_obj_strip(&nic->ip6_notify[i],&notify->node);
			efi_event_release(domain,notify->event);
			free(notify);
			__atomic_sub_fetch(&nic->state->ip6_notify_count,1,__ATOMIC_RELEASE);
		}
	}
	efi_status handle_status=nic->handle?
		efi_protocol_remove_handle(domain,nic->handle):EFI_SUCCESS;
	bool stub_blocked=handle_status!=EFI_SUCCESS;
	if(handle_status!=EFI_SUCCESS)log_warn(
		"efi-net: retaining NIC handle after teardown: %s",
		efi_status_to_string(handle_status)
	);
	if(handle_status!=EFI_SUCCESS){
		remember_nic_guard(state,nic->backing);
		if(handle_status==EFI_ACCESS_DENIED)
			efi_protocol_queue_remove_handle(domain,nic->handle);
	}
	if(nic->wait_handle){
		(void)efi_event_set_readiness(domain,nic->wait_handle,NULL,NULL);
		(void)efi_event_close(domain,nic->wait_handle);
	}
	if(nic->wait_event)efi_event_release(domain,nic->wait_event);
	if(nic->dev)netdev_put(nic->dev);
	free(nic->rx_slots);
	if(nic->backing){
		efi_status backing_status=efi_protocol_free_owned_guarded(
			domain,nic->backing,1
		);
		if(stub_blocked)defer_nic_stubs(domain,state,nic->backing);
		if(backing_status!=EFI_SUCCESS&&backing_status!=EFI_NOT_FOUND){
			log_warn(
				"efi-net: deferring NIC backing release: %s",
				efi_status_to_string(backing_status)
			);
			remember_nic_guard(state,nic->backing);
			defer_nic_stubs(domain,state,nic->backing);
		}
	}
	free(nic);
	(void)state;
}

static void fill_mode(efi_net_nic*nic,const net_device_info*info){
	efi_simple_network_mode*mode=&nic->mode;
	size_t max_packet_size=info->mtu?info->mtu:1500;
	memzero(mode,sizeof(*mode));
	mode->state=efi_simple_network_stopped;
	mode->hw_addr_size=ETH_ALEN;
	mode->media_header_size=EFI_NET_ETH_HEADER;
	mode->max_packet_size=max_packet_size+EFI_NET_ETH_HEADER;
	mode->receive_filter_mask=EFI_SIMPLE_NETWORK_RECEIVE_UNICAST|
		EFI_SIMPLE_NETWORK_RECEIVE_MULTICAST|EFI_SIMPLE_NETWORK_RECEIVE_BROADCAST|
		EFI_SIMPLE_NETWORK_RECEIVE_PROMISCUOUS|EFI_SIMPLE_NETWORK_RECEIVE_PROMISCUOUS_MULTICAST;
	mode->receive_filter_setting=EFI_SIMPLE_NETWORK_RECEIVE_UNICAST|EFI_SIMPLE_NETWORK_RECEIVE_BROADCAST;
	mode->max_mcast_filter_count=MAX_MCAST_FILTER_CNT;
	memcpy(mode->cur_addr.Addr,info->dev_addr,ETH_ALEN);
	memcpy(mode->perm_addr.Addr,info->dev_addr,ETH_ALEN);
	memset(mode->broadcast_addr.Addr,0xff,ETH_ALEN);
	mode->if_type=1;
	mode->mac_addr_changeable=1;
	mode->media_present_supported=1;
	mode->media_present=1;
	memcpy(nic->mac,info->dev_addr,ETH_ALEN);
	memcpy(nic->permanent_mac,info->dev_addr,ETH_ALEN);
	nic->receive_filter=mode->receive_filter_setting;
}

static bool rx_ready(void*context){
	efi_net_nic*nic=context;
	return __atomic_load_n(&nic->rx_count,__ATOMIC_ACQUIRE)||
		__atomic_load_n(&nic->dying,__ATOMIC_ACQUIRE);
}

int efi_net_nic_create(
	efi_domain*domain,efi_net_state*state,const net_device_info*info,
	efi_net_nic**output
){
	if(info->type!=ARPHRD_ETHER||info->addr_len!=ETH_ALEN)return EAFNOSUPPORT;
	net_device*dev=netdev_get_by_index(info->ifindex);
	if(!dev)return ENODEV;
	if(dev->incarnation!=info->incarnation){
		netdev_put(dev);
		return EAGAIN;
	}
	efi_net_nic*nic=zalloc(sizeof(*nic));
	if(!nic){
		netdev_put(dev);
		return ENOMEM;
	}
	__atomic_store_n(&nic->refs,1,__ATOMIC_RELEASE);
	nic->state=state;
	nic->dev=dev;
	nic->ifindex=info->ifindex;
	nic->incarnation=info->incarnation;
	strlcpy(nic->name,info->name,sizeof(nic->name));
	nic->wireless=cfg80211_netdev_is_wireless(dev);
	spinlock_init(&nic->rx_lock);
	fill_mode(nic,info);
	efi_status status=efi_domain_allocate_owned(domain,efi_bs_data,1,VM_READ|VM_WRITE,&nic->backing);
	if(status!=EFI_SUCCESS)goto fail;
	nic->rx_slots=calloc(EFI_NET_RX_SLOTS,sizeof(*nic->rx_slots));
	if(!nic->rx_slots)goto fail;
	status=efi_event_create(domain,0,0,0,0,&nic->wait_handle);
	if(status!=EFI_SUCCESS)goto fail;
	status=efi_event_pin(domain,nic->wait_handle,&nic->wait_event);
	if(status!=EFI_SUCCESS)goto fail;
	status=efi_event_set_readiness(domain,nic->wait_handle,rx_ready,nic);
	if(status!=EFI_SUCCESS)goto fail;
	nic->snp_interface=nic->backing+offsetof(efi_net_nic_pool,snp);
	nic->adapter_interface=nic->backing+offsetof(efi_net_nic_pool,adapter);
	nic->config_interface=nic->backing+offsetof(efi_net_nic_pool,config);
	if(info->flags&NETDEV_F_MULTICAST)nic->ip6_config_interface=nic->backing+offsetof(efi_net_nic_pool,ip6_config);
	nic->vlan_interface=nic->backing+offsetof(efi_net_nic_pool,vlan);
	nic->path_interface=nic->backing+offsetof(efi_net_nic_pool,path);
	efi_net_nic_pool pool={0};
	pool.snp=(efi_simple_network_protocol){
		.revision=EFI_SIMPLE_NETWORK_PROTOCOL_REVISION,
		.start=(void*)efi_net_stub(state,EFI_NET_SNP_START),
		.stop=(void*)efi_net_stub(state,EFI_NET_SNP_STOP),
		.initialize=(void*)efi_net_stub(state,EFI_NET_SNP_INITIALIZE),
		.reset=(void*)efi_net_stub(state,EFI_NET_SNP_RESET),
		.shutdown=(void*)efi_net_stub(state,EFI_NET_SNP_SHUTDOWN),
		.receive_filters=(void*)efi_net_stub(state,EFI_NET_SNP_RECEIVE_FILTERS),
		.station_address=(void*)efi_net_stub(state,EFI_NET_SNP_STATION_ADDRESS),
		.statistics=(void*)efi_net_stub(state,EFI_NET_SNP_STATISTICS),
		.mcast_ip_to_mac=(void*)efi_net_stub(state,EFI_NET_SNP_MCAST_IP_TO_MAC),
		.nvdata=(void*)efi_net_stub(state,EFI_NET_SNP_NVDATA),
		.getstatus=(void*)efi_net_stub(state,EFI_NET_SNP_GET_STATUS),
		.transmit=(void*)efi_net_stub(state,EFI_NET_SNP_TRANSMIT),
		.receive=(void*)efi_net_stub(state,EFI_NET_SNP_RECEIVE),
		.wait_for_packet=(efi_event)nic->wait_handle,
		.mode=(void*)(nic->backing+offsetof(efi_net_nic_pool,mode)),
	};
	pool.adapter=(efi_adapter_information_protocol){
		.get_information=(void*)efi_net_stub(state,EFI_NET_ADAPTER_GET_INFORMATION),
		.set_information=(void*)efi_net_stub(state,EFI_NET_ADAPTER_SET_INFORMATION),
		.get_supported_types=(void*)efi_net_stub(state,EFI_NET_ADAPTER_GET_SUPPORTED_TYPES),
	};
	pool.config=(efi_ip4_config2_protocol){
		.set_data=(void*)efi_net_stub(state,EFI_NET_CONFIG_SET_DATA),
		.get_data=(void*)efi_net_stub(state,EFI_NET_CONFIG_GET_DATA),
		.register_data_notify=(void*)efi_net_stub(state,EFI_NET_CONFIG_REGISTER_NOTIFY),
		.unregister_data_notify=(void*)efi_net_stub(state,EFI_NET_CONFIG_UNREGISTER_NOTIFY),
	};
	pool.ip6_config=(efi_ip6_config_protocol){
		.set_data=(void*)efi_net_stub(state,EFI_NET_IP6_CONFIG_SET),
		.get_data=(void*)efi_net_stub(state,EFI_NET_IP6_CONFIG_GET),
		.register_data_notify=(void*)efi_net_stub(state,EFI_NET_IP6_CONFIG_REGISTER),
		.unregister_data_notify=(void*)efi_net_stub(state,EFI_NET_IP6_CONFIG_UNREGISTER),
	};
	pool.ip4_binding=(efi_service_binding_protocol){
		.create_child=(void*)efi_net_stub(state,EFI_NET_BINDING_CREATE_CHILD),
		.destroy_child=(void*)efi_net_stub(state,EFI_NET_BINDING_DESTROY_CHILD),
	};
	pool.udp4_binding = pool.tcp4_binding = pool.arp_binding =
		pool.dns4_binding = pool.mnp_binding = pool.dhcp4_binding =
			pool.ip4_binding;
	pool.vlan=(efi_vlan_config_protocol){
		.set=(void*)efi_net_stub(state,EFI_NET_VLAN_SET),
		.find=(void*)efi_net_stub(state,EFI_NET_VLAN_FIND),
		.remove=(void*)efi_net_stub(state,EFI_NET_VLAN_REMOVE),
	};
	mac_addr_device_path mac={
		.header={MESSAGING_DEVICE_PATH,MSG_MAC_ADDR_DP,sizeof(mac_addr_device_path)},
		.type=1,
	};
	memcpy(mac.mac.Addr,info->dev_addr,ETH_ALEN);
	efi_device_path_protocol end={DEVICE_PATH_TYPE_END,DEVICE_PATH_SUB_TYPE_END,sizeof(end)};
	memcpy(pool.path,&mac,sizeof(mac));
	size_t path_length=sizeof(mac);
	uint16_t vlan_id=netdev_vlan_id(dev);
	if(vlan_id){
		vlan_device_path vlan={
			.header={MESSAGING_DEVICE_PATH,MSG_VLAN_DP,sizeof(vlan_device_path)},
			.vlan_id=vlan_id,
		};
		memcpy((uint8_t*)pool.path+path_length,&vlan,sizeof(vlan));
		path_length+=sizeof(vlan);
	}
	memcpy((uint8_t*)pool.path+path_length,&end,sizeof(end));
	memcpy(&pool.mode,&nic->mode,sizeof(nic->mode));
	if(mm_copy_to_user(domain->mm,nic->backing,&pool,sizeof(pool)))goto fail;
	efi_protocol_binding pairs[]={
		{gEfiSimpleNetworkProtocolGuid,nic->snp_interface},
		{gEfiAdapterInformationProtocolGuid,nic->adapter_interface},
		{gEfiIp4Config2ProtocolGuid,nic->config_interface},
		{gEfiIp4ServiceBindingProtocolGuid,nic->backing+offsetof(efi_net_nic_pool,ip4_binding)},
		{gEfiUdp4ServiceBindingProtocolGuid,nic->backing+offsetof(efi_net_nic_pool,udp4_binding)},
		{gEfiTcp4ServiceBindingProtocolGuid,nic->backing+offsetof(efi_net_nic_pool,tcp4_binding)},
		{gEfiArpServiceBindingProtocolGuid,nic->backing+offsetof(efi_net_nic_pool,arp_binding)},
		{gEfiDns4ServiceBindingProtocolGuid,nic->backing+offsetof(efi_net_nic_pool,dns4_binding)},
		{gEfiManagedNetworkServiceBindingProtocolGuid,nic->backing+offsetof(efi_net_nic_pool,mnp_binding)},
		{gEfiDhcp4ServiceBindingProtocolGuid,nic->backing+offsetof(efi_net_nic_pool,dhcp4_binding)},
		{gEfiVlanConfigProtocolGuid,nic->vlan_interface},
		{gEfiDevicePathProtocolGuid,nic->path_interface},
		{gEfiIp6ConfigProtocolGuid,nic->ip6_config_interface},
	};
	nic->handle=nic->backing;
	size_t pair_count=ARRAY_SIZE(pairs)-!nic->ip6_config_interface;
	status=efi_protocol_install_many(domain,&nic->handle,pairs,pair_count,false,true,NULL,NULL);
	if(status!=EFI_SUCCESS)goto fail;
	uintn_t flags=spinlock_lock_irqsave(&state->nic_lock);
	list_obj_add(&state->nics,&nic->node);
	spinlock_unlock_irqrestore(&state->nic_lock,flags);
	*output=nic;
	return 0;
fail:
	efi_net_nic_destroy(domain,state,nic);
	return EIO;
}

int efi_net_nic_update(efi_net_nic*nic,const net_device_info*info){
	if(nic->ifindex!=info->ifindex||nic->incarnation!=info->incarnation)return EAGAIN;
	if(info->addr_len!=ETH_ALEN)return EINVAL;
	strlcpy(nic->name,info->name,sizeof(nic->name));
	memcpy(nic->mac,info->dev_addr,ETH_ALEN);
	memcpy(nic->mode.cur_addr.Addr,info->dev_addr,ETH_ALEN);
	size_t max_packet_size=info->mtu?info->mtu:1500;
	nic->mode.max_packet_size=max_packet_size+EFI_NET_ETH_HEADER;
	efi_net_nic_pool*pool=(void*)mm_phys_to_virt(nic->backing);
	memcpy(pool->mode.cur_addr.Addr,info->dev_addr,ETH_ALEN);
	pool->mode.max_packet_size=max_packet_size+EFI_NET_ETH_HEADER;
	return 0;
}

bool efi_net_mac_unicast(const uint8_t*mac){
	return mac&&!(mac[0]&1)&&(mac[0]||mac[1]||mac[2]||mac[3]||mac[4]||mac[5]);
}

static bool receive_filtered(efi_net_nic*nic,const uint8_t*dest){
	uint32_t filter=__atomic_load_n(&nic->receive_filter,__ATOMIC_ACQUIRE);
	bool broadcast=true;
	for(unsigned i=0;i<ETH_ALEN;i++)if(dest[i]!=0xff)broadcast=false;
	if(broadcast)return !!(filter&EFI_SIMPLE_NETWORK_RECEIVE_BROADCAST);
	if(dest[0]&1){
		if(filter&EFI_SIMPLE_NETWORK_RECEIVE_PROMISCUOUS_MULTICAST)return true;
		if(!(filter&EFI_SIMPLE_NETWORK_RECEIVE_MULTICAST))return false;
		if(!nic->mode.mcast_filter_count)return true;
		for(unsigned i=0;i<nic->mode.mcast_filter_count;i++)
			if(!memcmp(dest,nic->mode.mcast_filter[i].Addr,ETH_ALEN))return true;
		return false;
	}
	if(filter&EFI_SIMPLE_NETWORK_RECEIVE_PROMISCUOUS)return true;
	return (filter&EFI_SIMPLE_NETWORK_RECEIVE_UNICAST)&&!memcmp(dest,nic->mac,ETH_ALEN);
}

int efi_net_receive(
	net_device*dev,uint16_t protocol,const void*packet,size_t length,
	const net_packet_info*info,void*private
){
	(void)protocol;
	efi_net_state*state=private;
	if(!dev||!packet||!info||!info->link_header||info->link_header_length!=EFI_NET_ETH_HEADER)
		return ENOPROTOOPT;
	size_t total=info->link_header_length+length;
	if(total>EFI_NET_FRAME_MAX)return ENOPROTOOPT;
	const uint8_t*header=info->link_header;
	int result=ENOPROTOOPT;
	uintn_t flags=spinlock_lock_irqsave(&state->nic_lock);
	for(list*l=list_first(state->nics);l;l=list_next(l)){
		container_val(nic,l,efi_net_nic,node);
		if(nic->ifindex!=dev->ifindex||nic->incarnation!=dev->incarnation)continue;
		if(!__atomic_load_n(&nic->started,__ATOMIC_ACQUIRE)||
			!__atomic_load_n(&nic->initialized,__ATOMIC_ACQUIRE)||
			__atomic_load_n(&nic->dying,__ATOMIC_ACQUIRE))continue;
		if(!receive_filtered(nic,header))continue;
		uintn_t ring=spinlock_lock_irqsave(&nic->rx_lock);
		if(nic->rx_count<EFI_NET_RX_SLOTS){
			efi_net_rx_slot*slot=&nic->rx_slots[nic->rx_head];
			slot->length=(uint16_t)total;
			memcpy(slot->data,info->link_header,info->link_header_length);
			memcpy(slot->data+info->link_header_length,packet,length);
			nic->rx_head=(nic->rx_head+1)%EFI_NET_RX_SLOTS;
			__atomic_add_fetch(&nic->rx_count,1,__ATOMIC_RELEASE);
			result=0;
		}
		spinlock_unlock_irqrestore(&nic->rx_lock,ring);
		break;
	}
	spinlock_unlock_irqrestore(&state->nic_lock,flags);
	if(result==0)efi_net_wake(state);
	return result;
}

static void child_pump_one(efi_net_child*child){
	switch(child->kind){
		case EFI_NET_CHILD_IP4:efi_net_ip4_pump(child);break;
		case EFI_NET_CHILD_UDP4:efi_net_udp4_pump(child);break;
		case EFI_NET_CHILD_TCP4:efi_net_tcp4_pump(child);break;
		case EFI_NET_CHILD_ARP:efi_net_arp_pump(child);break;
		case EFI_NET_CHILD_DNS4:
			efi_net_dns4_pump(child);
			break;
		case EFI_NET_CHILD_MNP:
			efi_net_mnp_pump(child);
			break;
		case EFI_NET_CHILD_DHCP4:
			efi_net_dhcp4_pump(child);
			break;
		}
}

uint32_t efi_net_process(efi_net_state *state)
{
	uint32_t retry = 0;
	if(!state)return false;
	mutex_lock_uninterruptible(&state->lock);
	if (!state->quiescing) {
		efi_net_mnp_orphans_recycle(state->domain, state, false);
	}
	if(!state->quiescing)for(list*l=list_first(state->nics);l;l=list_next(l)){
		container_val(nic,l,efi_net_nic,node);
		efi_net_ip6_config_refresh(state->domain,nic);
		for(list*c=list_first(nic->children);c;c=list_next(c)){
			container_val(child,c,efi_net_child,node);
			if (child->kind == EFI_NET_CHILD_MNP) {
				efi_net_rx_recycle(state->domain, child);
			}
			if (!(child->kind == EFI_NET_CHILD_DHCP4 &&
			      child->dhcp4_sync))
				child_pump_one(child);
			if (efi_net_request_retry(&child->rx_queue) ||
			    efi_net_request_retry(&child->tx_queue) ||
			    efi_net_request_retry(&child->connect_queue) ||
			    efi_net_request_retry(&child->accept_queue) ||
			    efi_net_request_retry(&child->close_queue) ||
			    child->arp_pending || child->dhcp4_event ||
			    child->dhcp4_tx_token ||
			    (child->kind == EFI_NET_CHILD_DHCP4 && child->sock))
				retry = EFI_NET_WORKER_IDLE_MS;
			else if (child->dhcp4_expiry) {
				uint64_t now = timer_read_milliseconds();
				uint64_t deadline = child->dhcp4_renew_at ?: child->dhcp4_expiry;
				if (deadline > child->dhcp4_expiry)
					deadline = child->dhcp4_expiry;
				uint64_t remaining=deadline<=now?1:deadline-now;
				uint32_t delay=remaining>UINT32_MAX?UINT32_MAX:
					(uint32_t)remaining;
				if (!retry || delay < retry)
					retry = delay;
			}
		}
	}
	mutex_unlock(&state->lock);
	return retry;
}

void efi_net_wake(efi_net_state*state){
	if(!state)return;
	uintn_t flags=spinlock_lock_irqsave(&state->worker_lock);
	if(!state->worker_stopping){
		state->worker_pending=true;
		wait_queue_wake_all(&state->worker_wait);
	}
	spinlock_unlock_irqrestore(&state->worker_lock,flags);
}

static int network_worker(void*context){
	efi_net_state*state=context;
	efi_domain*domain=state->domain;
	uint32_t retry = 0;
	for(;;){
		uintn_t flags=spinlock_lock_irqsave(&state->worker_lock);
		while(!state->worker_stopping&&!state->worker_pending&&efi_event_live(domain)){
			uint32_t idle=retry;
			if(__atomic_load_n(&state->ip6_notify_count,__ATOMIC_ACQUIRE)&&
				(!idle||idle>EFI_NET_IP6_NOTIFY_MS))idle=EFI_NET_IP6_NOTIFY_MS;
			int r=sched_handoff_wait(
				&state->worker_wait,&state->worker_lock,&flags,idle
			);
			if(r==ETIMEDOUT)break;
			if(r){
				spinlock_unlock_irqrestore(&state->worker_lock,flags);
				task_yield();
				flags=spinlock_lock_irqsave(&state->worker_lock);
			}
		}
		if(state->worker_stopping||!efi_event_live(domain)){
			spinlock_unlock_irqrestore(&state->worker_lock,flags);
			break;
		}
		state->worker_pending=false;
		spinlock_unlock_irqrestore(&state->worker_lock,flags);
		retry=efi_net_process(state);
	}
	uintn_t flags=spinlock_lock_irqsave(&state->worker_lock);
	task*pin=state->worker;
	state->worker=NULL;
	state->worker_present=false;
	state->worker_pending=false;
	wait_queue_wake_all(&state->worker_wait);
	spinlock_unlock_irqrestore(&state->worker_lock,flags);
	if(pin)task_put(pin);
	efi_domain_unref(domain);
	return 0;
}

int efi_net_worker_start(efi_net_state*state){
	if(!efi_event_live(state->domain))return ECANCELED;
	uintn_t flags=spinlock_lock_irqsave(&state->worker_lock);
	bool present=state->worker_present;
	spinlock_unlock_irqrestore(&state->worker_lock,flags);
	if(present)return 0;
	flags=spinlock_lock_irqsave(&state->nic_lock);
	bool nics=state->nics!=NULL;
	spinlock_unlock_irqrestore(&state->nic_lock,flags);
	if(!nics)return 0;
	efi_domain_ref(state->domain);
	task*worker=task_create_kernel("efi-network-worker",network_worker,state);
	if(!worker){
		efi_domain_unref(state->domain);
		return errno?:ENOMEM;
	}
	(void)task_set_oom_score_adj(worker,OOM_SCORE_ADJ_MIN);
	flags=spinlock_lock_irqsave(&state->worker_lock);
	if(state->worker_present||!efi_event_live(state->domain)){
		int r=efi_event_live(state->domain)?0:ECANCELED;
		spinlock_unlock_irqrestore(&state->worker_lock,flags);
		task_free(worker);
		efi_domain_unref(state->domain);
		return r;
	}
	state->worker=task_get(worker);
	state->worker_present=true;
	state->worker_stopping=false;
	state->worker_pending=true;
	spinlock_unlock_irqrestore(&state->worker_lock,flags);
	int r=task_start(worker);
	if(!r)return 0;
	flags=spinlock_lock_irqsave(&state->worker_lock);
	state->worker=NULL;
	state->worker_present=false;
	state->worker_pending=false;
	wait_queue_wake_all(&state->worker_wait);
	spinlock_unlock_irqrestore(&state->worker_lock,flags);
	task_put(worker);
	task_free(worker);
	efi_domain_unref(state->domain);
	return r;
}

void efi_net_worker_stop(efi_net_state*state){
	uintn_t flags=spinlock_lock_irqsave(&state->worker_lock);
	state->worker_stopping=true;
	state->worker_pending=false;
	wait_queue_wake_all(&state->worker_wait);
	while(state->worker_present){
		int r=wait_queue_wait_guarded_irqsave(&state->worker_wait,&state->worker_lock,&flags);
		if(r){
			spinlock_unlock_irqrestore(&state->worker_lock,flags);
			task_yield();
			flags=spinlock_lock_irqsave(&state->worker_lock);
		}
	}
	spinlock_unlock_irqrestore(&state->worker_lock,flags);
}

efi_status efi_net_errno(int error){
	switch(error){
		case 0:return EFI_SUCCESS;
		case EAGAIN:return EFI_NOT_READY;
		case ENOENT:case ENXIO:return EFI_NOT_FOUND;
		case EINVAL:return EFI_INVALID_PARAMETER;
		case EACCES:case EPERM:return EFI_ACCESS_DENIED;
		case ENOMEM:case ENOBUFS:return EFI_OUT_OF_RESOURCES;
		case EOPNOTSUPP:return EFI_UNSUPPORTED;
		case ETIMEDOUT:return EFI_TIMEOUT;
		case EEXIST:case EALREADY:return EFI_ALREADY_STARTED;
		case EADDRINUSE:return EFI_ACCESS_DENIED;
		case ECONNREFUSED:return EFI_CONNECTION_REFUSED;
		case ECONNRESET:case EPIPE:return EFI_CONNECTION_RESET;
		case EHOSTUNREACH:return EFI_HOST_UNREACHABLE;
		case ENETUNREACH:return EFI_NETWORK_UNREACHABLE;
		default:return EFI_DEVICE_ERROR;
	}
}

int efi_net_ifindex_socket(socket*sock,uint32_t ifindex){
	int value=(int)ifindex;
	socket_buffer option={.address=(uintn_t)&value,.length=sizeof(value)};
	return socket_setsockopt(sock,SOL_SOCKET,SO_BINDTOIFINDEX,&option);
}

efi_status efi_net_protocol(efi_domain*domain,efi_net_child*child,unsigned method,const uint64_t*args){
	if(child){
		switch(child->kind){
			case EFI_NET_CHILD_IP4:return efi_net_ip4(domain,child,method,args);
			case EFI_NET_CHILD_UDP4:return efi_net_udp4(domain,child,method,args);
			case EFI_NET_CHILD_TCP4:return efi_net_tcp4(domain,child,method,args);
			case EFI_NET_CHILD_ARP:return efi_net_arp(domain,child,method,args);
			case EFI_NET_CHILD_DNS4:
				return efi_net_dns4(domain, child, method,
						    args);
			case EFI_NET_CHILD_MNP:
				return efi_net_mnp(domain, child, method, args);
			case EFI_NET_CHILD_DHCP4:
				return efi_net_dhcp4(domain, child, method,
						     args);
			}
		return EFI_UNSUPPORTED;
	}
	efi_net_state*state=efi_provider_state(domain,EFI_PROVIDER_NETWORK);
	if(!state)return EFI_DEVICE_ERROR;
	for(list*l=list_first(state->nics);l;l=list_next(l)){
		container_val(nic,l,efi_net_nic,node);
		if(method<=EFI_NET_SNP_RECEIVE&&args[0]==nic->snp_interface)
			return efi_net_snp(domain,nic,method,args);
		if(method>=EFI_NET_ADAPTER_GET_INFORMATION&&method<=EFI_NET_ADAPTER_GET_SUPPORTED_TYPES&&
			args[0]==nic->adapter_interface)return efi_net_adapter(domain,nic,method,args);
		if(method>=EFI_NET_CONFIG_SET_DATA&&method<=EFI_NET_CONFIG_UNREGISTER_NOTIFY&&
			args[0]==nic->config_interface)return efi_net_config(domain,nic,method,args);
		if(method>=EFI_NET_VLAN_SET&&method<=EFI_NET_VLAN_REMOVE&&args[0]==nic->vlan_interface)
			return efi_net_vlan(domain,nic,method,args);
	}
	return EFI_INVALID_PARAMETER;
}
