// SPDX-License-Identifier: LGPL-3.0-or-later
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<net/if_arp.h>
#include<netinet/ip.h>
#include<netinet/tcp.h>
#include<netinet/udp.h>
#include<linux/if_packet.h>
#include<kernel/net/inet.h>
#include<kernel/net/ipv4.h>
#include<kernel/net/masquerade.h>
#include<kernel/net/random.h>
#include<kernel/time/timer.h>
#include"ipv4-private.h"

#define NAT_PORT_BASE 49152U
#define NAT_PORT_LAST UINT16_MAX
#define NAT_PORT_COUNT (NAT_PORT_LAST-NAT_PORT_BASE+1U)
#define NAT_UDP_IDLE_MS 120000U
#define NAT_TCP_IDLE_MS 300000U
#define NAT_TCP_SHORT_MS 30000U

typedef struct nat_link{
	uint32_t ifindex,incarnation;
}nat_link;

typedef struct nat_policy{
	nat_link lan,wan;
	uint32_t gateway,mask;
	unsigned prefix;
	uint64_t generation,owner;
}nat_policy;

typedef struct nat_flow{
	uint64_t expires;
	uint32_t client,remote,external;
	in_port_t client_port,remote_port,external_port;
	bool established,closing;
}nat_flow;

typedef struct nat_table{
	nat_flow flows[IPV4_MASQUERADE_FLOW_MAX];
	uint16_t slots[NAT_PORT_COUNT];
}nat_table;

typedef struct nat_packet{
	in_port_t src,dst;
	size_t check_offset;
	bool check,opener,reply,close;
}nat_packet;

static spinlock nat_lock=spinlock_initiator;
static nat_policy policy;
static nat_table tcp_table_v4,udp_table_v4;

static bool link_matches(const nat_link*link,const net_device*dev){
	return link->ifindex==dev->ifindex&&link->incarnation==dev->incarnation;
}

static bool link_available(net_device*dev){
	uintn_t flags=spinlock_lock_irqsave(&dev->lock);
	bool ready=dev->registered&&dev->type==ARPHRD_ETHER&&(dev->flags&NETDEV_F_UP);
	spinlock_unlock_irqrestore(&dev->lock,flags);
	return ready;
}

static void clear_policy_locked(void){
	policy=(nat_policy){.generation=policy.generation+1};
	memzero(&tcp_table_v4,sizeof(tcp_table_v4));
	memzero(&udp_table_v4,sizeof(udp_table_v4));
}

int ipv4_masquerade_start(net_device*lan,net_device*wan,uint32_t gateway,unsigned prefix,uint64_t owner){
	ipv4_address_info inside,outside;
	int r=0;
	if(!owner||!lan||!wan||lan==wan||prefix>30||!ipv4_address_usable(gateway,prefix))
		RET(EINVAL);
	spinlock_lock(&nat_lock);
	if(!link_available(lan)||!link_available(wan))r=ENETDOWN;
	else if(ipv4_address_get_exact(lan,gateway,&inside)||
		ipv4_address_get(wan,&outside))r=EADDRNOTAVAIL;
	else if(inside.prefix_length!=prefix||
		!((gateway^outside.address)&inside.netmask&outside.netmask))r=EINVAL;
	else if(policy.owner&&policy.owner!=owner)r=EBUSY;
	else if(!policy.owner||!link_matches(&policy.lan,lan)||
		!link_matches(&policy.wan,wan)||policy.gateway!=gateway||
		policy.prefix!=prefix){
		clear_policy_locked();
		policy=(nat_policy){
			.lan={lan->ifindex,lan->incarnation},
			.wan={wan->ifindex,wan->incarnation},
			.gateway=gateway,.mask=inside.netmask,.prefix=prefix,
			.generation=policy.generation,.owner=owner,
		};
	}
	spinlock_unlock(&nat_lock);
	return r;
}

void ipv4_masquerade_stop(uint64_t owner){
	spinlock_lock(&nat_lock);
	if(owner&&policy.owner==owner)clear_policy_locked();
	spinlock_unlock(&nat_lock);
}

void ipv4_masquerade_device_removed(net_device*dev){
	spinlock_lock(&nat_lock);
	if(link_matches(&policy.lan,dev)||link_matches(&policy.wan,dev))
		clear_policy_locked();
	spinlock_unlock(&nat_lock);
}

void ipv4_masquerade_address_removed(net_device*dev,uint32_t address){
	spinlock_lock(&nat_lock);
	if(link_matches(&policy.lan,dev)&&address==policy.gateway)clear_policy_locked();
	else if(link_matches(&policy.wan,dev)){
		policy.generation++;
		for(size_t i=0;i<IPV4_MASQUERADE_FLOW_MAX;i++){
			if(tcp_table_v4.flows[i].external==address)tcp_table_v4.flows[i].expires=0;
			if(udp_table_v4.flows[i].external==address)udp_table_v4.flows[i].expires=0;
		}
	}
	spinlock_unlock(&nat_lock);
}

bool ipv4_masquerade_link_active(net_device*dev){
	bool active;
	spinlock_lock(&nat_lock);
	active=link_matches(&policy.lan,dev)||link_matches(&policy.wan,dev);
	spinlock_unlock(&nat_lock);
	return active;
}

static nat_table*protocol_table(uint8_t protocol){
	if(protocol==IPPROTO_TCP)return &tcp_table_v4;
	if(protocol==IPPROTO_UDP)return &udp_table_v4;
	return NULL;
}

static nat_flow*port_flow(nat_table*table,unsigned index){
	uint16_t slot=table->slots[index];
	return slot?&table->flows[slot-1]:NULL;
}

bool ipv4_masquerade_port_reserved(uint8_t protocol,in_port_t port){
	nat_table*table=protocol_table(protocol);
	unsigned index=(unsigned)ntohs(port)-NAT_PORT_BASE;
	nat_flow*flow;
	bool reserved;
	if(!table||index>=NAT_PORT_COUNT)return false;
	spinlock_lock(&nat_lock);
	flow=port_flow(table,index);
	reserved=flow&&flow->expires>timer_read_milliseconds();
	spinlock_unlock(&nat_lock);
	return reserved;
}

static int packet_checksum(const struct iphdr*ip,const void*layer,size_t length,uint16_t*sum){
	inet_flow flow={0};
	inet_address_set_ipv4(&flow.local.address,ip->saddr);
	inet_address_set_ipv4(&flow.remote.address,ip->daddr);
	return inet_flow_checksum(&flow,ip->protocol,layer,length,sum);
}

static int parse_transport(const struct iphdr*ip,const void*data,size_t length,nat_packet*out){
	uint16_t sum;
	if(ip->protocol==IPPROTO_TCP){
		struct tcphdr tcp;
		if(length<sizeof(tcp))return EBADMSG;
		memcpy(&tcp,data,sizeof(tcp));
		if(!tcp.source||!tcp.dest||tcp.doff<5||(size_t)tcp.doff*4U>length)
			return EBADMSG;
		*out=(nat_packet){
			.src=tcp.source,.dst=tcp.dest,
			.check_offset=offsetof(struct tcphdr,check),.check=true,
			.opener=tcp.syn&&!tcp.ack&&!tcp.rst&&!tcp.fin,
			.reply=tcp.ack&&(tcp.syn!=tcp.rst)&&!tcp.fin,
			.close=tcp.fin||tcp.rst,
		};
	}else if(ip->protocol==IPPROTO_UDP){
		struct udphdr udp;
		if(length<sizeof(udp))return EBADMSG;
		memcpy(&udp,data,sizeof(udp));
		if(!udp.source||!udp.dest||ntohs(udp.len)!=length)return EBADMSG;
		*out=(nat_packet){
			.src=udp.source,.dst=udp.dest,.check=udp.check!=0,
			.check_offset=offsetof(struct udphdr,check),.opener=true,.reply=true,
		};
	}else return EPROTONOSUPPORT;
	if(out->check&&(packet_checksum(ip,data,length,&sum)||sum))return EBADMSG;
	return 0;
}

static void refresh_flow(nat_flow*flow,uint8_t protocol,const nat_packet*l4,bool reply,uint64_t now){
	if(protocol==IPPROTO_TCP){
		if(reply&&l4->reply&&!l4->close)flow->established=true;
		flow->closing=flow->closing||l4->close;
		flow->expires=now+(flow->established&&!flow->closing?NAT_TCP_IDLE_MS:NAT_TCP_SHORT_MS);
	}else flow->expires=now+NAT_UDP_IDLE_MS;
}

static int map_source(const nat_policy*active,const struct iphdr*ip,const nat_packet*l4,
	uint32_t source,in_port_t*mapped){
	spinlock*transport=ip->protocol==IPPROTO_TCP?&tcp_table_lock:&udp_table_lock;
	nat_table*table=protocol_table(ip->protocol);
	nat_flow*flow=NULL;
	uint64_t now;
	int r=EACCES;
	spinlock_lock(transport);
	spinlock_lock(&nat_lock);
	if(policy.generation!=active->generation)goto out;
	now=timer_read_milliseconds();
	unsigned free_slot=IPV4_MASQUERADE_FLOW_MAX,client_flows=0;
	for(unsigned i=0;i<IPV4_MASQUERADE_FLOW_MAX;i++){
		nat_flow*f=&table->flows[i];
		if(f->expires<=now){free_slot=i;continue;}
		if(f->client==ip->saddr)client_flows++;
		if(f->client!=ip->saddr||f->remote!=ip->daddr||
		   f->client_port!=l4->src||f->remote_port!=l4->dst||f->external!=source)
			continue;
		if(!l4->opener&&!f->established)goto out;
		flow=f;
		break;
	}
	if(!flow){
		const unsigned start=net_random_range(0,NAT_PORT_COUNT-1);
		unsigned index=NAT_PORT_COUNT,old;
		in_port_t port=0;
		if(!l4->opener)goto out;
		r=ENOSPC;
		if(free_slot==IPV4_MASQUERADE_FLOW_MAX||
		   client_flows>=IPV4_MASQUERADE_CLIENT_FLOW_MAX)goto out;
		for(unsigned i=0;i<IPV4_MASQUERADE_FLOW_MAX;i++){
			unsigned candidate=(i+start)%NAT_PORT_COUNT;
			nat_flow*f=port_flow(table,candidate);
			port=htons((uint16_t)(NAT_PORT_BASE+candidate));
			if((f&&f->expires>now)||
			   (ip->protocol==IPPROTO_TCP?tcp_port_in_use_locked(port):udp_port_in_use_locked(port)))
				continue;
			index=candidate;
			break;
		}
		if(index==NAT_PORT_COUNT)goto out;
		flow=&table->flows[free_slot];
		old=(unsigned)ntohs(flow->external_port)-NAT_PORT_BASE;
		if(old<NAT_PORT_COUNT&&table->slots[old]==free_slot+1)table->slots[old]=0;
		*flow=(nat_flow){
			.client=ip->saddr,.remote=ip->daddr,.external=source,
			.client_port=l4->src,.remote_port=l4->dst,
			.external_port=port,
		};
		table->slots[index]=(uint16_t)(free_slot+1);
	}
	refresh_flow(flow,ip->protocol,l4,false,now);
	*mapped=flow->external_port;
	r=0;
out:
	spinlock_unlock(&nat_lock);
	spinlock_unlock(transport);
	return r;
}

static int map_destination(const nat_policy*active,const struct iphdr*ip,const nat_packet*l4,
	uint32_t*destination,in_port_t*mapped){
	nat_table*table=protocol_table(ip->protocol);
	unsigned index=(unsigned)ntohs(l4->dst)-NAT_PORT_BASE;
	nat_flow*flow;
	int r=ENOPROTOOPT;
	uint64_t now;
	if(!table||index>=NAT_PORT_COUNT)return r;
	spinlock_lock(&nat_lock);
	flow=port_flow(table,index);
	now=timer_read_milliseconds();
	if(flow&&policy.generation==active->generation&&flow->expires>now&&flow->external==ip->daddr){
		r=EACCES;
		if(ip->ttl>1&&flow->remote==ip->saddr&&flow->remote_port==l4->src&&
		   (flow->established||l4->reply)){
			*destination=flow->client;
			*mapped=flow->client_port;
			refresh_flow(flow,ip->protocol,l4,true,now);
			r=0;
		}
	}
	spinlock_unlock(&nat_lock);
	return r;
}

static int forward(const ipv4_route_result*route,const void*packet,size_t length,
	const nat_packet*l4,bool reply,uint32_t address,in_port_t port){
	struct iphdr*ip;
	uint8_t*layer;
	uint16_t sum=0;
	int r=0;
	if(!(ip=malloc(length)))return ENOMEM;
	memcpy(ip,packet,length);
	layer=(uint8_t*)(ip+1);
	if(reply)ip->daddr=address;
	else ip->saddr=address;
	memcpy(layer+(reply?sizeof(port):0),&port,sizeof(port));
	ip->ttl--;
	ip->check=0;
	ip->check=internet_checksum(ip,sizeof(*ip));
	if(l4->check){
		memset(layer+l4->check_offset,0,sizeof(sum));
		r=packet_checksum(ip,layer,length-sizeof(*ip),&sum);
		if(!r){
			if(!sum&&ip->protocol==IPPROTO_UDP)sum=UINT16_MAX;
			memcpy(layer+l4->check_offset,&sum,sizeof(sum));
		}
	}
	if(!r)r=ipv4_link_output(route->device,route->source,ip->daddr,route->next_hop,
		ip,length,true,false);
	free(ip);
	return r;
}

int ipv4_masquerade_input(net_device*dev,const struct iphdr*ip,const void*data,size_t length,
	const net_packet_info*info,bool local){
	ipv4_route_result route;
	ipv4_address_info inside;
	net_device_info out;
	nat_policy active;
	nat_packet l4;
	uint32_t address=0,destination=ip->daddr;
	in_port_t port=0;
	int r,miss=local?ENOPROTOOPT:EHOSTUNREACH;
	bool selected;

	spinlock_lock(&nat_lock);
	active=policy;
	selected=link_matches(local?&active.wan:&active.lan,dev);
	spinlock_unlock(&nat_lock);
	if(!selected||!protocol_table(ip->protocol))return miss;
	if(info&&(info->packet_type!=PACKET_HOST||info->rx_segments>1))return miss;
	if(ip->ihl!=5||!ipv4_address_usable(ip->saddr,32)||!ipv4_address_usable(ip->daddr,32))
		return miss;
	if(local&&!ipv4_address_on_device(dev,ip->daddr))return miss;
	if(!local&&(((ip->saddr^active.gateway)&active.mask)||
	   !ipv4_address_usable(ip->saddr,active.prefix)||!((ip->daddr^active.gateway)&active.mask)))
		return EACCES;
	if((r=parse_transport(ip,(const uint8_t*)data+sizeof(*ip),length-sizeof(*ip),&l4)))
		return local?miss:r;
	if(local&&(r=map_destination(&active,ip,&l4,&destination,&port)))return r;
	if(ip->ttl<=1)return EHOSTUNREACH;
	if((r=ipv4_route_lookup(destination,(local?active.lan:active.wan).ifindex,false,&route)))return r;
	if(!link_matches(local?&active.lan:&active.wan,route.device)||!link_available(route.device)||
	   ipv4_destination_broadcast(route.device,destination)||
	   ipv4_destination_broadcast(route.device,route.next_hop)||
	   !ipv4_address_on_device(route.device,route.source)){
		r=EHOSTUNREACH;
		goto out;
	}
	if(local){
		if(route.next_hop!=destination||route.source!=active.gateway||
		   ipv4_address_get_exact(route.device,active.gateway,&inside)||
		   inside.netmask!=active.mask){r=EHOSTUNREACH;goto out;}
		address=destination;
	}else{
		if(!((route.source^active.gateway)&active.mask)||
		   ipv4_address_get_exact(dev,active.gateway,&inside)||
		   inside.netmask!=active.mask){r=EHOSTUNREACH;goto out;}
		address=route.source;
	}
	r=netdev_get_info(route.device,&out);
	if(!r&&length>(route.mtu?MIN(route.mtu,out.mtu):out.mtu))r=EMSGSIZE;
	if(!r&&!local)r=map_source(&active,ip,&l4,address,&port);
	if(!r)r=forward(&route,data,length,&l4,local,address,port);
out:
	netdev_put(route.device);
	return r;
}
