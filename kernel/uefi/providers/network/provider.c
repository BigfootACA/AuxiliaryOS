/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"network-private.h"
#include"../discovery.h"
#include<kernel/net/event.h>

static const uint8_t argument_counts[EFI_NET_METHOD_COUNT] = {
	[EFI_NET_SNP_START] = 1,
	[EFI_NET_SNP_STOP] = 1,
	[EFI_NET_SNP_INITIALIZE] = 3,
	[EFI_NET_SNP_RESET] = 2,
	[EFI_NET_SNP_SHUTDOWN] = 1,
	[EFI_NET_SNP_RECEIVE_FILTERS] = 6,
	[EFI_NET_SNP_STATION_ADDRESS] = 3,
	[EFI_NET_SNP_STATISTICS] = 4,
	[EFI_NET_SNP_MCAST_IP_TO_MAC] = 4,
	[EFI_NET_SNP_NVDATA] = 5,
	[EFI_NET_SNP_GET_STATUS] = 3,
	[EFI_NET_SNP_TRANSMIT] = 7,
	[EFI_NET_SNP_RECEIVE] = 7,
	[EFI_NET_ADAPTER_GET_INFORMATION] = 4,
	[EFI_NET_ADAPTER_SET_INFORMATION] = 4,
	[EFI_NET_ADAPTER_GET_SUPPORTED_TYPES] = 3,
	[EFI_NET_CONFIG_SET_DATA] = 4,
	[EFI_NET_CONFIG_GET_DATA] = 4,
	[EFI_NET_CONFIG_REGISTER_NOTIFY] = 3,
	[EFI_NET_CONFIG_UNREGISTER_NOTIFY] = 3,
	[EFI_NET_BINDING_CREATE_CHILD] = 2,
	[EFI_NET_BINDING_DESTROY_CHILD] = 2,
	[EFI_NET_IP4_GET_MODE_DATA] = 4,
	[EFI_NET_IP4_CONFIGURE] = 2,
	[EFI_NET_IP4_GROUPS] = 3,
	[EFI_NET_IP4_ROUTES] = 5,
	[EFI_NET_IP4_TRANSMIT] = 2,
	[EFI_NET_IP4_RECEIVE] = 2,
	[EFI_NET_IP4_CANCEL] = 2,
	[EFI_NET_IP4_POLL] = 1,
	[EFI_NET_UDP4_GET_MODE_DATA] = 5,
	[EFI_NET_UDP4_CONFIGURE] = 2,
	[EFI_NET_UDP4_GROUPS] = 3,
	[EFI_NET_UDP4_ROUTES] = 5,
	[EFI_NET_UDP4_TRANSMIT] = 2,
	[EFI_NET_UDP4_RECEIVE] = 2,
	[EFI_NET_UDP4_CANCEL] = 2,
	[EFI_NET_UDP4_POLL] = 1,
	[EFI_NET_TCP4_GET_MODE_DATA] = 6,
	[EFI_NET_TCP4_CONFIGURE] = 2,
	[EFI_NET_TCP4_ROUTES] = 5,
	[EFI_NET_TCP4_CONNECT] = 2,
	[EFI_NET_TCP4_ACCEPT] = 2,
	[EFI_NET_TCP4_TRANSMIT] = 2,
	[EFI_NET_TCP4_RECEIVE] = 2,
	[EFI_NET_TCP4_CLOSE] = 2,
	[EFI_NET_TCP4_CANCEL] = 2,
	[EFI_NET_TCP4_POLL] = 1,
	[EFI_NET_ARP_CONFIGURE] = 2,
	[EFI_NET_ARP_ADD] = 6,
	[EFI_NET_ARP_FIND] = 7,
	[EFI_NET_ARP_DELETE] = 3,
	[EFI_NET_ARP_FLUSH] = 1,
	[EFI_NET_ARP_REQUEST] = 4,
	[EFI_NET_ARP_CANCEL] = 3,
	[EFI_NET_VLAN_SET] = 3,
	[EFI_NET_VLAN_FIND] = 4,
	[EFI_NET_VLAN_REMOVE] = 2,
	[EFI_NET_DNS4_GET_MODE_DATA] = 2,
	[EFI_NET_DNS4_CONFIGURE] = 2,
	[EFI_NET_DNS4_HOST_NAME_TO_IP] = 3,
	[EFI_NET_DNS4_IP_TO_HOST_NAME] = 3,
	[EFI_NET_DNS4_GENERAL_LOOKUP] = 5,
	[EFI_NET_DNS4_UPDATE_CACHE] = 4,
	[EFI_NET_DNS4_POLL] = 1,
	[EFI_NET_DNS4_CANCEL] = 2,
	[EFI_NET_MNP_GET_MODE_DATA] = 3,
	[EFI_NET_MNP_CONFIGURE] = 2,
	[EFI_NET_MNP_MCAST_IP_TO_MAC] = 4,
	[EFI_NET_MNP_GROUPS] = 3,
	[EFI_NET_MNP_TRANSMIT] = 2,
	[EFI_NET_MNP_RECEIVE] = 2,
	[EFI_NET_MNP_CANCEL] = 2,
	[EFI_NET_MNP_POLL] = 1,
	[EFI_NET_DHCP4_GET_MODE_DATA] = 2,
	[EFI_NET_DHCP4_CONFIGURE] = 2,
	[EFI_NET_DHCP4_START] = 2,
	[EFI_NET_DHCP4_RENEW_REBIND] = 3,
	[EFI_NET_DHCP4_RELEASE] = 1,
	[EFI_NET_DHCP4_STOP] = 1,
	[EFI_NET_DHCP4_BUILD] = 7,
	[EFI_NET_DHCP4_TRANSMIT_RECEIVE] = 2,
	[EFI_NET_DHCP4_PARSE] = 4,
	[EFI_NET_IP6_CONFIG_SET] = 4,
	[EFI_NET_IP6_CONFIG_GET] = 4,
	[EFI_NET_IP6_CONFIG_REGISTER] = 3,
	[EFI_NET_IP6_CONFIG_UNREGISTER] = 3,
};

static unsigned network_argument_count(unsigned method){
	return method<ARRAY_SIZE(argument_counts)?argument_counts[method]:0;
}

static efi_net_child_call_hook child_call_hook;
static void*child_call_hook_data;
efi_net_request_hook efi_net_request_begin_hook;
void *efi_net_request_begin_hook_data;

void efi_net_test_set_child_call_hook(efi_net_child_call_hook hook,void*data){
	__atomic_store_n(&child_call_hook_data,data,__ATOMIC_RELAXED);
	__atomic_store_n(&child_call_hook,hook,__ATOMIC_RELEASE);
}

void efi_net_test_set_request_begin_hook(efi_net_request_hook hook,void *data){
	__atomic_store_n(&efi_net_request_begin_hook_data,data,__ATOMIC_RELAXED);
	__atomic_store_n(&efi_net_request_begin_hook,hook,__ATOMIC_RELEASE);
}

static efi_net_nic*find_interface(efi_net_state*state,unsigned method,uintn_t address){
	for(list*l=list_first(state->nics);l;l=list_next(l)){
		container_val(nic,l,efi_net_nic,node);
		if(method<=EFI_NET_SNP_RECEIVE&&address==nic->snp_interface)return nic;
		if(method>=EFI_NET_ADAPTER_GET_INFORMATION&&method<=EFI_NET_ADAPTER_GET_SUPPORTED_TYPES&&
			address==nic->adapter_interface)return nic;
		if(method>=EFI_NET_CONFIG_SET_DATA&&method<=EFI_NET_CONFIG_UNREGISTER_NOTIFY&&
			address==nic->config_interface)return nic;
		if(method>=EFI_NET_IP6_CONFIG_SET&&method<=EFI_NET_IP6_CONFIG_UNREGISTER&&
			address==nic->ip6_config_interface)return nic;
		if(method==EFI_NET_VLAN_SET||method==EFI_NET_VLAN_FIND||method==EFI_NET_VLAN_REMOVE){
			if(address==nic->vlan_interface)return nic;
		}
	}
	return NULL;
}

static efi_status invoke_network(efi_domain*domain,void*data,unsigned method,const uint64_t*args){
	efi_net_state*state=data;
	bool ip6_config=method>=EFI_NET_IP6_CONFIG_SET&&method<=EFI_NET_IP6_CONFIG_UNREGISTER;
	if(method>=EFI_NET_METHOD_COUNT)return EFI_UNSUPPORTED;
	if(!args[0]||args[0]>UINTN_MAX)return ip6_config?EFI_INVALID_PARAMETER:EFI_UNSUPPORTED;
	efi_status status=EFI_INVALID_PARAMETER;
	if (method >= EFI_NET_IP4_GET_MODE_DATA &&
	    method <= EFI_NET_DHCP4_PARSE) {
		efi_net_child*child=efi_net_child_get(state,(uintn_t)args[0]);
		if(child){
			efi_net_child_call_hook hook=__atomic_load_n(
				&child_call_hook,__ATOMIC_ACQUIRE
			);
			if(hook)hook(__atomic_load_n(&child_call_hook_data,__ATOMIC_RELAXED));
			mutex_lock_uninterruptible(&state->lock);
			status=efi_net_protocol(domain,child,method,args);
			mutex_unlock(&state->lock);
			efi_net_child_put(domain,state,child);
		}
		return status;
	}
	mutex_lock_uninterruptible(&state->lock);
	if(!state->quiescing){
		if(method==EFI_NET_BINDING_CREATE_CHILD){
			for(list*l=list_first(state->nics);l&&status==EFI_INVALID_PARAMETER;l=list_next(l)){
				container_val(nic,l,efi_net_nic,node);
				if(args[0]==nic->backing+offsetof(efi_net_nic_pool,ip4_binding)){
					status=efi_net_create_child(domain,nic,EFI_NET_CHILD_IP4,args[1]);
				}else if(args[0]==nic->backing+offsetof(efi_net_nic_pool,udp4_binding)){
					status=efi_net_create_child(domain,nic,EFI_NET_CHILD_UDP4,args[1]);
				}else if(args[0]==nic->backing+offsetof(efi_net_nic_pool,tcp4_binding)){
					status=efi_net_create_child(domain,nic,EFI_NET_CHILD_TCP4,args[1]);
				}else if(args[0]==nic->backing+offsetof(efi_net_nic_pool,arp_binding)){
					status=efi_net_create_child(domain,nic,EFI_NET_CHILD_ARP,args[1]);
				} else if (args[0] ==
					   nic->backing +
						   offsetof(efi_net_nic_pool,
							    dns4_binding)) {
					status = efi_net_create_child(
						domain, nic, EFI_NET_CHILD_DNS4,
						args[1]);
				} else if (args[0] ==
					   nic->backing +
						   offsetof(efi_net_nic_pool,
							    mnp_binding)) {
					status = efi_net_create_child(
						domain, nic, EFI_NET_CHILD_MNP,
						args[1]);
				} else if (args[0] ==
					   nic->backing +
						   offsetof(efi_net_nic_pool,
							    dhcp4_binding)) {
					status = efi_net_create_child(
						domain, nic,
						EFI_NET_CHILD_DHCP4, args[1]);
				}
			}
		}else if(method==EFI_NET_BINDING_DESTROY_CHILD){
			if(args[1]>UINTN_MAX||!args[1]||
				!efi_protocol_handle_valid(domain,(uintn_t)args[1])){
				status=EFI_INVALID_PARAMETER;
			}else status=EFI_UNSUPPORTED;
			for(list*l=list_first(state->nics);l&&status==EFI_UNSUPPORTED;l=list_next(l)){
				container_val(nic,l,efi_net_nic,node);
				for(list*c=list_first(nic->children);c;c=list_next(c)){
					container_val(child,c,efi_net_child,node);
					if(child->handle!=(uintn_t)args[1])continue;
					if(child->owner!=state->owner){
						status=EFI_ACCESS_DENIED;
						break;
					}
					uintn_t binding=nic->backing;
					switch(child->kind){
						case EFI_NET_CHILD_IP4:
							binding+=offsetof(efi_net_nic_pool,ip4_binding);break;
						case EFI_NET_CHILD_UDP4:
							binding+=offsetof(efi_net_nic_pool,udp4_binding);break;
						case EFI_NET_CHILD_TCP4:
							binding+=offsetof(efi_net_nic_pool,tcp4_binding);break;
						case EFI_NET_CHILD_ARP:
							binding+=offsetof(efi_net_nic_pool,arp_binding);break;
						case EFI_NET_CHILD_DNS4:
							binding += offsetof(
								efi_net_nic_pool,
								dns4_binding);
							break;
						case EFI_NET_CHILD_MNP:
							binding += offsetof(
								efi_net_nic_pool,
								mnp_binding);
							break;
						case EFI_NET_CHILD_DHCP4:
							binding += offsetof(
								efi_net_nic_pool,
								dhcp4_binding);
							break;
						}
					if(args[0]==binding)status=efi_net_destroy_child(domain,nic,args[1]);
					break;
				}
			}
		}else{
			efi_net_nic*nic=find_interface(state,method,(uintn_t)args[0]);
			if(nic){
				if(ip6_config)status=efi_net_ip6_config(domain,nic,method,args);
				else status=efi_net_protocol(domain,NULL,method,args);
			}
		}
	}
	mutex_unlock(&state->lock);
	return status;
}

static void claim_owner(efi_net_state*state){
	task*current=task_current();
	if(!state->owner&&current&&current->mm)state->owner=task_get(current);
}

static int foreground_network(efi_domain*domain,void*data){
	(void)domain;
	efi_net_state*state=data;
	mutex_lock_uninterruptible(&state->lock);
	claim_owner(state);
	mutex_unlock(&state->lock);
	return 0;
}

static int refresh_network(efi_domain*domain,void*data,efi_provider_refresh_kind kind){
	(void)kind;
	efi_net_state*state=data;
	size_t written=0,total=0;
	int r=netdev_snapshot(NULL,0,&written,&total);
	if(r)return r;
	if(total>EFI_NET_NIC_MAX*4U)total=EFI_NET_NIC_MAX*4U;
	net_device_info*info=total?calloc(total,sizeof(*info)):NULL;
	if(total&&!info)return ENOMEM;
	r=netdev_snapshot(info,total,&written,&total);
	if(r){
		free(info);
		return r;
	}
	mutex_lock_uninterruptible(&state->lock);
	for(list*l=list_first(state->nics);l;l=list_next(l)){
		container_val(nic,l,efi_net_nic,node);
		nic->owner=0;
	}
	for(size_t i=0;i<written;i++){
		if(info[i].type!=ARPHRD_ETHER||has_bit(info[i].flags,NETDEV_F_LOOPBACK))continue;
		efi_net_nic*nic=NULL;
		for(list*l=list_first(state->nics);l;l=list_next(l)){
			container_val(found,l,efi_net_nic,node);
			if(found->ifindex==info[i].ifindex&&found->incarnation==info[i].incarnation){
				nic=found;
				break;
			}
		}
		if(nic){
			if(efi_net_nic_update(nic,&info[i])!=0)continue;
			nic->owner=1;
		}else{
			if(efi_net_nic_create(domain,state,&info[i],&nic)!=0)continue;
			nic->owner=1;
		}
	}
	for(list*l=list_first(state->nics);l;){
		container_val(nic,l,efi_net_nic,node);
		l=list_next(l);
		if(nic->owner)continue;
		uintn_t flags=spinlock_lock_irqsave(&state->nic_lock);
		list_obj_strip(&state->nics,&nic->node);
		spinlock_unlock_irqrestore(&state->nic_lock,flags);
		efi_net_nic_destroy(domain,state,nic);
	}
	mutex_unlock(&state->lock);
	free(info);
	if(!r)r=efi_net_worker_start(state);
	return r;
}

static int create_network(efi_domain*domain,void**output){
	efi_net_state*state=zalloc(sizeof(*state));
	if(!state)return ENOMEM;
	state->domain=domain;
	claim_owner(state);
	mutex_init(&state->lock,"efi-network");
	spinlock_init(&state->nic_lock);
	spinlock_init(&state->worker_lock);
	spinlock_init(&state->teardown_guard_lock);
	state->worker_wait=(wait_queue)wait_queue_initiator("efi-network-worker");
	state->teardown_guards=calloc(EFI_PROTOCOL_LIMIT,sizeof(*state->teardown_guards));
	state->teardown_guard_limit=state->teardown_guards?EFI_PROTOCOL_LIMIT:0;
	state->teardown_guard_overflow=!state->teardown_guards;
	efi_status status=efi_provider_stubs_create(domain,EFI_PROVIDER_NETWORK,EFI_NET_METHOD_COUNT,&state->stubs);
	if(status!=EFI_SUCCESS){
		free(state->teardown_guards);
		free(state);
		return ENOMEM;
	}
	state->handler=(net_packet_handler){
		.protocol=NET_PROTOCOL_ALL,
		.receive=efi_net_receive,
		.private=state,
	};
	if(net_packet_handler_register(&state->handler)){
		(void)efi_domain_free_owned(domain,state->stubs,1);
		free(state->teardown_guards);
		free(state);
		return EIO;
	}
	state->handler_registered=true;
	*output=state;
	return 0;
}

static void quiesce_network(efi_domain*domain,void*data){
	efi_net_state*state=data;
	efi_net_worker_stop(state);
	mutex_lock_uninterruptible(&state->lock);
	state->quiescing=true;
	if(state->handler_registered){
		while(net_packet_handler_unregister(&state->handler)==EBUSY)task_msleep(1);
		state->handler_registered=false;
	}
	while(state->nics){
		container_val(nic,list_first(state->nics),efi_net_nic,node);
		uintn_t flags=spinlock_lock_irqsave(&state->nic_lock);
		list_obj_strip(&state->nics,&nic->node);
		spinlock_unlock_irqrestore(&state->nic_lock,flags);
		efi_net_nic_destroy(domain,state,nic);
	}
	efi_net_mnp_orphans_recycle(domain, state, true);
	mutex_unlock(&state->lock);
}

static void destroy_network(efi_domain*domain,void*data){
	efi_net_state*state=data;
	quiesce_network(domain,state);
	size_t guard_count=state->teardown_guard_count;
	bool guard_overflow=state->teardown_guard_overflow;
	uintn_t*guards=state->teardown_guards;
	state->teardown_guards=NULL;
	if(state->stubs){
		if(guards&&guard_count&&!guard_overflow)
			(void)efi_protocol_defer_owned_free_many(
				domain,state->stubs,1,guards,guard_count
			);
		else if(!guard_overflow)
			(void)efi_protocol_free_owned_guarded(domain,state->stubs,1);
	}
	free(guards);
	if(state->owner)task_put(state->owner);
	free(state);
}

static const efi_provider_ops network_provider={
	.type=EFI_PROVIDER_NETWORK,
	.create=create_network,
	.refresh=refresh_network,
	.destroy=destroy_network,
	.quiesce=quiesce_network,
	.foreground=foreground_network,
	.argument_count=network_argument_count,
	.invoke=invoke_network,
};

REGISTER_EFI_PROVIDER(network_provider);

static void network_changed(const netdev_event*event){
	(void)event;
	efi_provider_discovery_changed();
}

static const netdev_event_observer network_observer={
	.name="efi-network",
	.event=network_changed,
};

REGISTER_NETDEV_EVENT_OBSERVER(efi_network,network_observer);
