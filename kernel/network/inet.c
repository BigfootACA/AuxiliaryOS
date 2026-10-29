/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Address-family-independent Internet transport registry.
 */

#define TAG "inet"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<string.h>
#include<kernel/core/kernel.h>
#include<kernel/net/inet.h>
#include<kernel/core/spinlock.h>

static spinlock inet_registry_lock=spinlock_initiator;
static const inet_network_ops*inet_networks[AF_MAX];
static inet_transport_protocol*inet_transports;

int inet_network_register(const inet_network_ops*ops){
	if(
		unlikely(
			!ops||ops->family<=AF_UNSPEC||ops->family>=AF_MAX||
			!ops->parse_address||!ops->store_address||!ops->is_local||
			!ops->is_multicast||!ops->is_broadcast||!ops->route||
			!ops->checksum||!ops->output
		)
	)RET(EINVAL);
	spinlock_lock(&inet_registry_lock);
	if(inet_networks[ops->family]){
		spinlock_unlock(&inet_registry_lock);
		RET(EEXIST);
	}
	inet_networks[ops->family]=ops;
	spinlock_unlock(&inet_registry_lock);
	return 0;
}

const inet_network_ops*inet_network_get(sa_family_t family){
	const inet_network_ops*ops=NULL;
	if(family>=AF_MAX){
		SETERR(EAFNOSUPPORT);
		return NULL;
	}
	spinlock_lock(&inet_registry_lock);
	ops=inet_networks[family];
	spinlock_unlock(&inet_registry_lock);
	if(!ops)SETERR(EAFNOSUPPORT);
	return ops;
}

int inet_transport_register(inet_transport_protocol*protocol){
	inet_transport_protocol*it;
	if(
		unlikely(
			!protocol||protocol->type<=0||
			protocol->protocol<=IPPROTO_IP||protocol->protocol>UINT8_MAX||
			!protocol->create||!protocol->receive
		)
	)RET(EINVAL);
	spinlock_lock(&inet_registry_lock);
	for(it=inet_transports;it;it=it->next){
		if(
			it==protocol||it->protocol==protocol->protocol||
			(it->type==protocol->type&&it->default_protocol&&protocol->default_protocol)
		)break;
	}
	if(it||protocol->registered){
		spinlock_unlock(&inet_registry_lock);
		RET(EEXIST);
	}
	protocol->active=0;
	protocol->next=inet_transports;
	inet_transports=protocol;
	protocol->registered=true;
	spinlock_unlock(&inet_registry_lock);
	return 0;
}

int inet_transport_unregister(inet_transport_protocol*protocol){
	inet_transport_protocol**at;
	if(unlikely(!protocol))RET(EINVAL);
	spinlock_lock(&inet_registry_lock);
	for(at=&inet_transports;*at&&*at!=protocol;at=&(*at)->next);
	if(!*at){
		spinlock_unlock(&inet_registry_lock);
		RET(ENOENT);
	}
	if(protocol->active){
		spinlock_unlock(&inet_registry_lock);
		RET(EBUSY);
	}
	*at=protocol->next;
	protocol->next=NULL;
	protocol->registered=false;
	spinlock_unlock(&inet_registry_lock);
	return 0;
}

static void inet_transport_put(inet_transport_protocol*protocol){
	if(!protocol)return;
	spinlock_lock(&inet_registry_lock);
	WARN_ON(!protocol->active);
	if(protocol->active)protocol->active--;
	spinlock_unlock(&inet_registry_lock);
}

int inet_transport_socket_create(socket*sock,int protocol){
	inet_transport_protocol*it,*found=NULL;
	int r;
	if(unlikely(!sock))RET(EINVAL);
	if(unlikely(!inet_network_get((sa_family_t)sock->domain)))
		return errno?:EAFNOSUPPORT;
	spinlock_lock(&inet_registry_lock);
	for(it=inet_transports;it;it=it->next){
		if(it->type!=sock->type)continue;
		if((protocol==IPPROTO_IP&&it->default_protocol)||protocol==it->protocol){
			found=it;
			found->active++;
			break;
		}
	}
	spinlock_unlock(&inet_registry_lock);
	if(!found)RET(
		sock->type==SOCK_STREAM||sock->type==SOCK_DGRAM?
		EPROTONOSUPPORT:ESOCKTNOSUPPORT
	);
	sock->protocol=found->protocol;
	r=found->create(sock,found->protocol);
	inet_transport_put(found);
	if(r)sock->protocol=protocol;
	return r;
}

int inet_transport_receive(
	uint8_t protocol,const inet_packet_info*info,const void*payload,size_t length
){
	inet_transport_protocol*it;
	inet_transport_protocol*found=NULL;
	int(*receive)(const inet_packet_info*,const void*,size_t)=NULL;
	if(unlikely(!info||(!payload&&length)))RET(EINVAL);
	if(
		unlikely(
			info->source.family==AF_UNSPEC||
			info->source.family!=info->destination.family
		)
	)RET(EAFNOSUPPORT);
	if(unlikely(!inet_network_get(info->destination.family)))
		return errno?:EAFNOSUPPORT;
	spinlock_lock(&inet_registry_lock);
	for(it=inet_transports;it;it=it->next)if(it->protocol==protocol){
		receive=it->receive;
		found=it;
		found->active++;
		break;
	}
	spinlock_unlock(&inet_registry_lock);
	if(receive){
		int r=receive(info,payload,length);
		inet_transport_put(found);
		return r;
	}
	if(found)inet_transport_put(found);
	return SETERR(ENOPROTOOPT);
}

int inet_transport_error(
	uint8_t protocol,const inet_flow*flow,
	const inet_transport_error_info*info
){
	inet_transport_protocol*it;
	inet_transport_protocol*found=NULL;
	int(*error)(const inet_flow*,const inet_transport_error_info*)=NULL;
	if(
		unlikely(
			!flow||!info||
			flow->local.address.family==AF_UNSPEC||
			flow->local.address.family!=flow->remote.address.family
		)
	)RET(EINVAL);
	if(unlikely(!inet_network_get(flow->remote.address.family)))
		return errno?:EAFNOSUPPORT;
	spinlock_lock(&inet_registry_lock);
	for(it=inet_transports;it;it=it->next)if(it->protocol==protocol){
		error=it->error;
		found=it;
		found->active++;
		break;
	}
	spinlock_unlock(&inet_registry_lock);
	if(error){
		int r=error(flow,info);
		inet_transport_put(found);
		return r;
	}
	if(found)inet_transport_put(found);
	return SETERR(ENOPROTOOPT);
}

int inet_address_parse(
	sa_family_t family,const socket_address*address,bool allow_unspec,
	inet_endpoint_address*out
){
	const inet_network_ops*ops=inet_network_get(family);
	if(!ops)return errno?:EAFNOSUPPORT;
	return ops->parse_address(address,allow_unspec,out);
}

void inet_address_store(
	socket_address*address,const inet_endpoint_address*endpoint
){
	const inet_network_ops*ops;
	if(!address||!endpoint)return;
	ops=inet_network_get(endpoint->address.family);
	if(ops)ops->store_address(address,endpoint);
}

bool inet_address_is_local(const inet_address*address,uint32_t ifindex){
	const inet_network_ops*ops;
	if(!address)return false;
	ops=inet_network_get(address->family);
	return ops&&ops->is_local(address,ifindex);
}

bool inet_ifindex_loopback(uint32_t ifindex){
	net_device*dev;
	bool loopback;
	if(!ifindex||!(dev=netdev_get_by_index(ifindex)))return false;
	loopback=!!(__atomic_load_n(&dev->flags,__ATOMIC_ACQUIRE)&NETDEV_F_LOOPBACK);
	netdev_put(dev);
	return loopback;
}

bool inet_address_is_multicast(const inet_address*address){
	const inet_network_ops*ops;
	if(!address)return false;
	ops=inet_network_get(address->family);
	return ops&&ops->is_multicast(address);
}

bool inet_address_is_broadcast(
	const inet_address*address,uint32_t ifindex
){
	const inet_network_ops*ops;
	if(!address)return false;
	ops=inet_network_get(address->family);
	return ops&&ops->is_broadcast(address,ifindex);
}

static const inet_network_ops*inet_flow_network_get(
	const inet_flow*flow,bool allow_unspec_local
){
	sa_family_t local,remote;
	if(unlikely(!flow)){
		SETERR(EINVAL);
		return NULL;
	}
	local=flow->local.address.family;
	remote=flow->remote.address.family;
	if(
		unlikely(
			remote==AF_UNSPEC||
			(local!=remote&&!(allow_unspec_local&&local==AF_UNSPEC))
		)
	){
		SETERR(EAFNOSUPPORT);
		return NULL;
	}
	if(
		unlikely(
			flow->local.ifindex&&flow->remote.ifindex&&
			flow->local.ifindex!=flow->remote.ifindex
		)
	){
		SETERR(EINVAL);
		return NULL;
	}
	return inet_network_get(remote);
}

int inet_flow_route(inet_flow*flow,inet_route*route,bool dont_route){
	const inet_network_ops*ops;
	inet_endpoint_address remote;
	inet_flow selected;
	sa_family_t family;
	in_port_t local_port;
	uint32_t local_flowinfo;
	uint32_t scoped_ifindex;
	int r;
	if(route)memzero(route,sizeof(*route));
	ops=inet_flow_network_get(flow,true);
	if(!ops)return errno?:EAFNOSUPPORT;
	selected=*flow;
	scoped_ifindex=selected.local.ifindex?:selected.remote.ifindex;
	selected.local.ifindex=scoped_ifindex;
	family=selected.remote.address.family;
	local_port=selected.local.port;
	local_flowinfo=selected.local.flowinfo;
	remote=selected.remote;
	r=ops->route(&selected,route,dont_route);
	if(unlikely(!r&&(selected.local.address.family!=family||
		selected.remote.address.family!=family||
		selected.local.port!=local_port||
		selected.local.flowinfo!=local_flowinfo||
		!inet_address_equal(&selected.remote.address,&remote.address)||
		selected.remote.port!=remote.port||
		selected.remote.flowinfo!=remote.flowinfo||
		selected.remote.ifindex!=remote.ifindex||
		(scoped_ifindex&&selected.local.ifindex!=scoped_ifindex&&
		!inet_address_is_local(&selected.remote.address,0)))))RET(EIO);
	if(unlikely(!r&&route&&(!route->path_mtu||!route->transport_mtu||
		route->transport_mtu>route->path_mtu)))RET(EIO);
	if(!r)*flow=selected;
	return r;
}

int inet_flow_checksum(
	const inet_flow*flow,uint8_t protocol,const void*data,size_t length,
	uint16_t*out
){
	const inet_network_ops*ops;
	if(unlikely(!flow||!out||(!data&&length)))RET(EINVAL);
	*out=0;
	ops=inet_flow_network_get(flow,false);
	if(!ops)return errno?:EAFNOSUPPORT;
	return ops->checksum(flow,protocol,data,length,out);
}

int inet_flow_output_loop(
	const inet_flow*flow,uint8_t protocol,const void*data,size_t length,
	uint8_t hop_limit,bool nonblock,bool allow_broadcast,bool dont_route,
	bool multicast_loop
){
	const inet_network_ops*ops;
	if(unlikely(!flow||(!data&&length)))RET(EINVAL);
	ops=inet_flow_network_get(flow,false);
	if(!ops)return errno?:EAFNOSUPPORT;
	return ops->output(
		flow,protocol,data,length,hop_limit,nonblock,allow_broadcast,dont_route,
		multicast_loop
	);
}

int inet_flow_output(
	const inet_flow*flow,uint8_t protocol,const void*data,size_t length,
	uint8_t hop_limit,bool nonblock,bool allow_broadcast,bool dont_route
){
	return inet_flow_output_loop(
		flow,protocol,data,length,hop_limit,nonblock,allow_broadcast,
		dont_route,true
	);
}

int inet_socket_ioctl(
	socket*sock,uint64_t action,uint64_t value,struct mm_struct*mm,
	intn_t*result
){
	const inet_network_ops*ops;
	if(unlikely(!sock))RET(EINVAL);
	ops=inet_network_get((sa_family_t)sock->domain);
	if(!ops)return errno?:EAFNOSUPPORT;
	if(!ops->ioctl)RET(ENOTTY);
	return ops->ioctl(sock,action,value,mm,result);
}

uint32_t inet_checksum_partial(const void*data,size_t length,uint32_t sum){
	const uint8_t*bytes=data;
	if(!bytes||!length)
		return sum;
	sum=(sum&0xffffU)+(sum>>16);
	/* Bound each chunk so every carry survives the fold. */
	while(length>=2){
		if(!((uintptr_t)bytes&3U)&&length>=4){
			size_t words=MIN(length/4,(size_t)4096);

			length-=words*4;
			while(words--){
				uint32_t word;

				__builtin_memcpy(&word,
					__builtin_assume_aligned(bytes,4),sizeof(word));
				word=ntohl(word);
				sum+=(word>>16)+(word&0xffffU);
				bytes+=4;
			}
		}else{
			size_t words=(uintptr_t)bytes&1U?
				MIN(length/2,(size_t)4096):1;
			length-=words*2;
			while(words--){
				sum+=((uint16_t)bytes[0]<<8)|bytes[1];
				bytes+=2;
			}
		}
		sum=(sum&0xffffU)+(sum>>16);
	}
	if(length)sum+=(uint16_t)bytes[0]<<8;
	return sum;
}

uint16_t inet_checksum_finish(uint32_t sum){
	while(sum>>16)sum=(sum&0xffffU)+(sum>>16);
	return htons((uint16_t)~sum);
}
