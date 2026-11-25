/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "ipv6-selftest"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<string.h>
#include<sys/socket.h>
#include<net/if_arp.h>
#include<net/route.h>
#include<netinet/in.h>
#include<netinet/icmp6.h>
#include<netinet/udp.h>
#include<linux/if_ether.h>
#include<linux/ipv6.h>
#include<linux/ipv6_route.h>
#include<kernel/fs/filesystem.h>
#include<kernel/net/ethernet.h>
#include<kernel/net/inet.h>
#include<kernel/net/ipv6.h>
#include<kernel/core/log.h>
#include<kernel/net/netdevice.h>
#include<kernel/net/socket.h>
#include<kernel/task/task.h>
#include<kernel/task/workqueue.h>
#include<kernel/tests/selftest.h>
#include"../../../network/ipv6/ipv6-private.h"
#include"ipv6-selftest-private.h"

static int ipv6_ref_xmit(net_device*dev,const void*packet,size_t length){
	(void)dev;
	(void)packet;
	(void)length;
	return 0;
}

static const net_device_ops ipv6_ref_ops={
	.start_xmit=ipv6_ref_xmit,
};

typedef struct ipv6_idle_counts{
	unsigned rs,dad;
}ipv6_idle_counts;

static int ipv6_count_discovery(net_device*dev,const void*packet,size_t length){
	const uint8_t*bytes=packet;
	ipv6_idle_counts*counts=netdev_priv(dev);
	struct ipv6hdr ip;
	if(length<=ETH_HLEN+sizeof(ip))return 0;
	memcpy(&ip,bytes+ETH_HLEN,sizeof(ip));
	if(ip.nexthdr!=IPPROTO_ICMPV6)return 0;
	unsigned type=bytes[ETH_HLEN+sizeof(ip)];
	if(type==ND_ROUTER_SOLICIT)__atomic_add_fetch(&counts->rs,1,__ATOMIC_RELEASE);
	if(type==ND_NEIGHBOR_SOLICIT&&ipv6_address_unspecified(&ip.saddr))
		__atomic_add_fetch(&counts->dad,1,__ATOMIC_RELEASE);
	return 0;
}

static const net_device_ops ipv6_idle_ops={.start_xmit=ipv6_count_discovery};

static int ipv6_idle_receive_ra(net_device*dev,const struct in6_addr*peer){
	struct{
		struct ipv6hdr ip;
		struct nd_router_advert ra;
		uint8_t dns[24];
	}packet={0};
	packet.ip.version=6;
	packet.ip.payload_len=htons(sizeof(packet)-sizeof(packet.ip));
	packet.ip.nexthdr=IPPROTO_ICMPV6;
	packet.ip.hop_limit=255;
	packet.ip.saddr=*peer;
	packet.ip.daddr=(struct in6_addr){.s6_addr={0xff,2,0,0,0,0,0,0,0,0,0,0,0,0,0,1}};
	packet.ra.nd_ra_type=ND_ROUTER_ADVERT;
	packet.ra.nd_ra_router_lifetime=htons(1);
	packet.dns[0]=ND_OPT_RDNSS;
	packet.dns[1]=3;
	ipv6_test_store_be32(packet.dns+4,1);
	memcpy(packet.dns+8,peer,sizeof(*peer));
	packet.ra.nd_ra_cksum=ipv6_test_checksum(&packet.ip.saddr,&packet.ip.daddr,
		&packet.ra,sizeof(packet)-sizeof(packet.ip));
	return netdev_receive(dev,ETH_P_IPV6,&packet,sizeof(packet));
}

static unsigned ipv6_idle_resources(net_device*dev){
	unsigned resources=0;
	spinlock_lock(&ipv6_config_lock);
	for(ipv6_route_entry*r=ipv6_routes;r;r=r->next)
		if(r->dev==dev&&(r->flags&RTF_EXPIRES))resources|=BIT(0);
	for(ipv6_dns_entry*d=ipv6_dns_servers;d;d=d->next)
		if(d->dev==dev)resources|=BIT(1);
	for(ipv6_pmtu_entry*p=ipv6_pmtus;p;p=p->next)
		if(p->dev==dev)resources|=BIT(2);
	spinlock_unlock(&ipv6_config_lock);
	spinlock_lock(&ipv6_fragment_lock);
	for(ipv6_fragment_queue*f=ipv6_fragments;f;f=f->next)
		if(f->dev==dev)resources|=BIT(3);
	spinlock_unlock(&ipv6_fragment_lock);
	return resources;
}

static int ipv6_maintenance_test(void){
	static const struct in6_addr timed={
		.s6_addr={0x20,0x01,0x0d,0xb8,0,0,0,0,0,0,0,0,0,0,0,1},
	};
	static const uint8_t mac[ETH_ALEN]={0x02,0,0,0,0,1};
	static const struct in6_addr local={.s6_addr={0xfe,0x80,0,0,0,0,0,0,0,0,0,0xff,0xfe,0,0,1}};
	static const struct in6_addr peer={.s6_addr={0xfe,0x80,0,0,0,0,0,0,0,0,0,0,0,0,0,2}};
	static const uint8_t fragment[8]={0};
	net_device*dev;
	ipv6_address_info address;
	ipv6_idle_counts*counts;
	unsigned failed=0;
	#define check_maintenance(expr,desc) do{ \
		if(!(expr)){log_error("FAIL: %s",desc);failed++;} \
	}while(0)
	check_maintenance(!delayed_work_pending(&ipv6_maintenance_work),
		"IPv6 maintenance sleeps with only loopback");
	dev=netdev_alloc(sizeof(*counts),"ip6idle%d",&ipv6_idle_ops);
	if(!dev)return ENOMEM;
	counts=netdev_priv(dev);
	dev->type=ARPHRD_ETHER;
	dev->addr_len=ETH_ALEN;
	dev->flags=NETDEV_F_BROADCAST|NETDEV_F_MULTICAST;
	memcpy(dev->dev_addr,mac,ETH_ALEN);
	if(netdev_register(dev)||netdev_set_up(dev,true)){
		failed++;
		goto out;
	}
	uint64_t now=ipv6_now_ms();
	check_maintenance(!ipv6_address_get_exact(dev,&local,&address)&&
		(address.flags&IPV6_ADDRESS_F_TENTATIVE),"IPv6 link-local address begins DAD");
	check_maintenance(!ipv6_address_add_owned(dev,&timed,64,0,0,now+1400,now+4000),
		"add an IPv6 address with finite lifetimes");
	task_msleep(1700);
	check_maintenance(ipv6_address_on_device(dev,&local)&&
		__atomic_load_n(&counts->dad,__ATOMIC_ACQUIRE)>=IPV6_DAD_TRANSMITS,
		"IPv6 DAD transmits and clears tentative at its deadline");
	spinlock_lock(&ipv6_config_lock);
	ipv6_address_entry*entry=ipv6_address_find_locked(dev,&timed);
	bool deprecated=entry&&(entry->flags&IPV6_ADDRESS_F_DEPRECATED);
	spinlock_unlock(&ipv6_config_lock);
	check_maintenance(deprecated,"IPv6 deprecates an address at its preferred deadline");
	for(unsigned i=0;i<500;i++){
		if(__atomic_load_n(&counts->rs,__ATOMIC_ACQUIRE)>=IPV6_RS_TRANSMITS)break;
		task_msleep(20);
	}
	check_maintenance(__atomic_load_n(&counts->rs,__ATOMIC_ACQUIRE)==IPV6_RS_TRANSMITS,
		"IPv6 sends and retransmits router solicitations");
	check_maintenance(!ipv6_address_add(dev,&timed,64,0),
		"IPv6 removes an expired address without a lookup");
	(void)ipv6_address_delete(dev,&timed);
	uint32_t mtu,ifindex;
	check_maintenance(!ipv6_pmtu_update_lifetime(&local,&peer,IPV6_MIN_MTU,1000,&mtu,&ifindex)&&
		mtu==IPV6_MIN_MTU&&ifindex==dev->ifindex,"IPv6 learns a finite PMTU");
	check_maintenance(!ipv6_idle_receive_ra(dev,&peer),"IPv6 accepts finite router and DNS lifetimes");
	check_maintenance(!ipv6_test_fragment_receive(dev,&peer,&local,1,IPPROTO_UDP,0,true,
		fragment,sizeof(fragment)),"IPv6 queues an incomplete fragment");
	check_maintenance(ipv6_idle_resources(dev)==0xf,"IPv6 queues all four finite resource types");
	task_msleep(1400);
	check_maintenance(ipv6_idle_resources(dev)==BIT(3),"IPv6 expires route, DNS and PMTU without lookups");
	for(unsigned i=0;i<32&&ipv6_idle_resources(dev);i++)task_msleep(1000);
	check_maintenance(!ipv6_idle_resources(dev),"IPv6 discards an incomplete fragment at timeout");
	task_msleep(150);
	check_maintenance(!delayed_work_pending(&ipv6_maintenance_work),
		"IPv6 maintenance sleeps once an up interface has no deadlines");
out:
	if(dev->registered)(void)netdev_unregister(dev);
	netdev_put(dev);
	return failed?EIO:0;
	#undef check_maintenance
}
REGISTER_DRIVER_SELFTEST(ipv6_idle,"ipv6-idle","IPv6 idle maintenance self test",
	ipv6_maintenance_test,SELFTEST_EXPLICIT);

int ipv6_selftest(void){
	static const struct in6_addr loopback=IN6ADDR_LOOPBACK_INIT;
	static const uint8_t mac[ETH_ALEN]={0x02,0x00,0x00,0x12,0x34,0x56};
	static const uint8_t peer_mac[ETH_ALEN]={0x02,0x00,0x00,0x65,0x43,0x21};
	static const char payload[]="ipv6 udp loopback";
	const struct in6_addr expected_linklocal={
		.s6_addr={0xfe,0x80,0,0,0,0,0,0,0,0,0,0xff,0xfe,0x12,0x34,0x56},
	};
	const struct in6_addr peer={
		.s6_addr={0xfe,0x80,0,0,0,0,0,0,0,0,0,0xff,0xfe,0x65,0x43,0x21},
	};
	const struct in6_addr global={
		.s6_addr={0x20,0x01,0x0d,0xb8,0,1,0,0,0,0,0,0xff,0xfe,0x12,0x34,0x56},
	};
	const struct in6_addr dns_server={
		.s6_addr={0x20,0x01,0x48,0x60,0x48,0x60,0,0,0,0,0,0,0,0x88,0x88},
	};
	net_device*dev=NULL,*lo=NULL;
	ipv6_address_info address;
	ipv6_route_info route;
	ipv6_route_info routes[8];
	ipv6_neighbor_info neighbor;
	ipv6_dns_info dns[8];
	file*receiver=NULL,*sender=NULL;
	unsigned failed=0;
	size_t written=0,total=0,sent=0,received=0;
	uint8_t hardware[ETH_ALEN]={0};
	char output[64]={0};
	#define check(expr,desc) do{ \
		if(!(expr)){ \
			log_error("FAIL: %s",desc); \
			failed++; \
		} \
	}while(0)
	check(
		ipv6_prefix_match(
			&(struct in6_addr){.s6_addr={0x20,0x01,0x0d,0xb8,0,0,0,0,0,1}},
			&(struct in6_addr){.s6_addr={0x20,0x01,0x0d,0xb8}},64
		),
		"match an IPv6 prefix"
	);
	lo=netdev_get_by_name("lo");
	check(lo!=NULL,"find IPv6 loopback device");
	if(lo)check(ipv6_address_get_exact(lo,&loopback,&address)==0&&address.prefix_length==128,"configure ::1/128 on loopback");
	check(
		ipv6_route_snapshot(&route,1,&written,&total)==0&&total>=1,
		"expose connected IPv6 routes"
	);
	if(lo){
		net_device*resolved=NULL;
		struct in6_addr source={0},next_hop={0};
		route=(ipv6_route_info){
			.destination=IN6ADDR_LOOPBACK_INIT,
			.prefix_length=128,
			.metric=0,
			.flags=RTF_UP|RTF_REJECT,
			.ifindex=lo->ifindex,
		};
		check(
			ipv6_route_add(&route)==0,
			"install a conflicting reject route for ::1"
		);
		check(
			ipv6_route_resolve(&loopback,0,&resolved,&source,&next_hop)==0&&resolved==lo&&ipv6_address_equal(&source,&loopback),
			"prefer an exact local address over a reject route"
		);
		if(resolved)netdev_put(resolved);
		check(
			ipv6_route_delete(&route)==0,
			"remove the conflicting loopback route"
		);
	}
	dev=netdev_alloc(sizeof(ipv6_test_netdev_state),"ip6test%d",&ipv6_test_netdev_ops);
	check(dev!=NULL,"allocate an IPv6 test interface");
	if(dev){
		dev->type=ARPHRD_ETHER;
		dev->addr_len=ETH_ALEN;
		dev->flags=NETDEV_F_BROADCAST|NETDEV_F_MULTICAST;
		memcpy(dev->dev_addr,mac,ETH_ALEN);
		check(netdev_register(dev)==0,"register an IPv6 test interface");
		/*
		 * A registered interface still drops everything it receives until it
		 * is up, the way a real one does, so every receive check below needs
		 * this first.
		 */
		check(netdev_set_up(dev,true)==0,"bring the IPv6 test interface up");
		if(dev->registered){
			check(
				ipv6_link_local_ensure(dev)==0&&
				ipv6_address_get_exact(dev,&expected_linklocal,&address)==0&&
				address.prefix_length==64&&
				(address.flags&IPV6_ADDRESS_F_AUTOCONF)&&
				has_bit(dev->flags,NETDEV_F_ALLMULTI)&&dev->allmulti==1,
				"derive an EUI-64 link-local address"
			);
			{
				struct{
					ethernet_header ethernet;
					uint8_t ip[sizeof(struct ipv6hdr)];
				}__attribute__((packed))packet={0};
				struct ipv6hdr ip={0};
				static const uint8_t all_nodes_hardware[ETH_ALEN]={0x33,0x33,0,0,0,1};
				static const struct in6_addr all_nodes={
					.s6_addr={0xff,0x02,0,0,0,0,0,0,0,0,0,0,0,0,0,1},
				};
				memcpy(packet.ethernet.destination,all_nodes_hardware,ETH_ALEN);
				memcpy(packet.ethernet.source,peer_mac,ETH_ALEN);
				packet.ethernet.protocol=htons(ETH_P_IPV6);
				ip.version=6;
				ip.nexthdr=IPPROTO_NONE;
				ip.hop_limit=1;
				ip.saddr=peer;
				ip.daddr=all_nodes;
				memcpy(packet.ip,&ip,sizeof(ip));
				check(
					ethernet_receive(dev,&packet,sizeof(packet))==0,
					"receive IPv6 all-nodes Ethernet multicast"
				);
			}
			{
				static const struct in6_addr all_nodes={
					.s6_addr={0xff,0x02,0,0,0,0,0,0,0,0,0,0,0,0,0,1},
				};
				struct ipv6hdr packet={
					.version=6,
					.nexthdr=IPPROTO_NONE,
					.hop_limit=64,
					.saddr=IN6ADDR_LOOPBACK_INIT,
					.daddr=all_nodes,
				};
				check(
					netdev_receive(dev,ETH_P_IPV6,&packet,sizeof(packet))==EPROTO,
					"reject a loopback source on Ethernet"
				);
				packet.saddr=peer,packet.daddr=loopback;
				check(
					netdev_receive(dev,ETH_P_IPV6,&packet,sizeof(packet))==EPROTO,
					"reject a loopback destination on Ethernet"
				);
			}
			{
				struct ipv6_test_ra_packet{
					struct ipv6hdr ip;
					struct nd_router_advert advertisement;
					uint8_t source_link_address[8];
					uint8_t prefix[32];
					uint8_t rdnss[24];
					uint8_t mtu[8];
				}packet;
				static const struct in6_addr all_nodes={
					.s6_addr={0xff,0x02,0,0,0,0,0,0,0,0,0,0,0,0,0,1},
				};
				struct in6_addr prefix={
					.s6_addr={0x20,0x01,0x0d,0xb8,0,1},
				};
				bool found_default=false,found_prefix=false,found_dns=false;
				memzero(&packet,sizeof(packet));
				packet.ip.version=6;
				packet.ip.payload_len=htons(sizeof(packet)-sizeof(packet.ip));
				packet.ip.nexthdr=IPPROTO_ICMPV6;
				packet.ip.hop_limit=255;
				packet.ip.saddr=peer,packet.ip.daddr=all_nodes;
				packet.advertisement.nd_ra_type=ND_ROUTER_ADVERT;
				packet.advertisement.nd_ra_curhoplimit=64;
				packet.advertisement.nd_ra_router_lifetime=htons(1800);
				packet.source_link_address[0]=ND_OPT_SOURCE_LINKADDR;
				packet.source_link_address[1]=1;
				memcpy(packet.source_link_address+2,peer_mac,ETH_ALEN);
				packet.prefix[0]=ND_OPT_PREFIX_INFORMATION;
				packet.prefix[1]=4,packet.prefix[2]=64;
				packet.prefix[3]=ND_OPT_PI_FLAG_ONLINK|ND_OPT_PI_FLAG_AUTO;
				ipv6_test_store_be32(packet.prefix+4,3600);
				ipv6_test_store_be32(packet.prefix+8,1800);
				memcpy(packet.prefix+16,&prefix,sizeof(prefix));
				packet.rdnss[0]=ND_OPT_RDNSS,packet.rdnss[1]=3;
				ipv6_test_store_be32(packet.rdnss+4,1200);
				memcpy(packet.rdnss+8,&dns_server,sizeof(dns_server));
				packet.mtu[0]=ND_OPT_MTU,packet.mtu[1]=1;
				ipv6_test_store_be32(packet.mtu+4,1500);
				packet.advertisement.nd_ra_cksum=ipv6_test_checksum(
					&peer,&all_nodes,&packet.advertisement,
					sizeof(packet)-sizeof(packet.ip)
				);
				check(
					netdev_receive(dev,ETH_P_IPV6,&packet,sizeof(packet))==0,
					"accept a valid router advertisement"
				);
				check(
					ipv6_address_get_exact(dev,&global,&address)==0&&
					address.prefix_length==64&&
					(address.flags&IPV6_ADDRESS_F_TENTATIVE)&&
					address.valid_lifetime>=3599&&
					address.preferred_lifetime>=1799,
					"configure an RFC 4862 SLAAC address"
				);
				written=total=0;
				check(
					ipv6_route_snapshot(routes,ARRAYLEN(routes),&written,&total)==0,
					"snapshot advertised IPv6 routes"
				);
				for(size_t i=0;i<written;i++){
					if(routes[i].ifindex!=dev->ifindex)continue;
					if(routes[i].prefix_length==0&&ipv6_address_equal(&routes[i].gateway,&peer))
						found_default=true;
					if(routes[i].prefix_length==64&&ipv6_prefix_match(&prefix,&routes[i].destination,64))
						found_prefix=true;
				}
				check(
					found_default&&found_prefix,
					"install advertised default and on-link routes"
				);
				written=total=0;
				check(
					ipv6_dns_snapshot(dns,ARRAYLEN(dns),&written,&total)==0,
					"snapshot RDNSS servers"
				);
				for(size_t i=0;i<written;i++)
					if(dns[i].ifindex==dev->ifindex&&ipv6_address_equal(&dns[i].server,&dns_server)&&dns[i].lifetime>=1199)found_dns=true;
				check(found_dns,"retain RDNSS lifetime information");
				packet.ip.hop_limit=64;
				check(
					netdev_receive(dev,ETH_P_IPV6,&packet,sizeof(packet))==EPROTO,
					"reject an RA with a non-255 hop limit"
				);
				check(ipv6_interface_policy_set(dev,true,true,true,0,23)==0,
					"set the advertised default route ranking");
				written=0;
				found_default=false;
				(void)ipv6_route_snapshot(routes,ARRAYLEN(routes),&written,NULL);
				for(size_t i=0;i<written;i++)
					if(routes[i].ifindex==dev->ifindex&&
					   !routes[i].prefix_length&&!routes[i].metric&&
					   routes[i].priority==23)found_default=true;
				check(found_default,"rerank an existing RA default without a new RA");
				check(ipv6_interface_policy_set(dev,true,true,false,0,23)==0,
					"disable RA defaults on a configured interface");
				written=0;
				found_default=found_prefix=false;
				(void)ipv6_route_snapshot(routes,ARRAYLEN(routes),&written,NULL);
				for(size_t i=0;i<written;i++){
					if(routes[i].ifindex!=dev->ifindex)continue;
					if(!routes[i].prefix_length)found_default=true;
					if(routes[i].prefix_length==64&&
					   ipv6_prefix_match(&prefix,&routes[i].destination,64))
						found_prefix=true;
				}
				check(!found_default&&found_prefix,
					"withdraw RA default without withdrawing its on-link prefix");
			}
			{
				struct{
					struct ipv6hdr ip;
					struct nd_neighbor_solicit solicitation;
				}packet;
				struct in6_addr solicited={
					.s6_addr={0xff,0x02,0,0,0,0,0,0,0,0,0,1,0xff,0,0,0},
				};
				memcpy(solicited.s6_addr+13,global.s6_addr+13,3);
				memzero(&packet,sizeof(packet));
				packet.ip.version=6;
				packet.ip.payload_len=htons(sizeof(packet.solicitation));
				packet.ip.nexthdr=IPPROTO_ICMPV6;
				packet.ip.hop_limit=255;
				packet.ip.daddr=solicited;
				packet.solicitation.nd_ns_type=ND_NEIGHBOR_SOLICIT;
				packet.solicitation.nd_ns_target=global;
				packet.solicitation.nd_ns_cksum=ipv6_test_checksum(
					&packet.ip.saddr,&solicited,&packet.solicitation,
					sizeof(packet.solicitation)
				);
				check(
					netdev_receive(dev,ETH_P_IPV6,&packet,sizeof(packet))==0&&ipv6_address_get_exact(dev,&global,&address)==0&&
					(address.flags&IPV6_ADDRESS_F_DADFAILED),
					"mark a tentative address duplicate after DAD conflict"
				);
			}
			{
				struct ipv6hdr packet={
					.version=6,
					.nexthdr=IPPROTO_NONE,
					.hop_limit=1,
					.saddr=peer,
					.daddr={.s6_addr={0xff,0x02,0,0,0,0,0,0,0,0,0,0,0,0x12,0x34}},
				};
				check(
					netdev_receive(dev,ETH_P_IPV6,&packet,sizeof(packet))==EHOSTUNREACH,
					"reject multicast without membership"
				);
			}
			check(
				ipv6_neighbor_set(dev,&peer,peer_mac,IPV6_NEIGHBOR_F_PERMANENT)==0&&
				ipv6_neighbor_lookup(dev,&peer,hardware,NULL)==0&&!memcmp(hardware,peer_mac,ETH_ALEN),
				"store an IPv6 neighbour entry"
			);
			check(
				ipv6_neighbor_snapshot(&neighbor,1,&written,&total)==0&&total>=1,
				"snapshot IPv6 neighbours"
			);
			check(
				netdev_unregister(dev)==0,
				"unregister the IPv6 test interface"
			);
			check(
				ipv6_address_get_exact(dev,&expected_linklocal,&address)==EADDRNOTAVAIL&&
				ipv6_address_get_exact(dev,&global,&address)==EADDRNOTAVAIL&&ipv6_neighbor_lookup(dev,&peer,hardware,NULL)==ENXIO,
				"clean IPv6 interface state on unregister"
			);
		}
	}
	if(lo){
		const struct in6_addr route_source={
			.s6_addr={0x20,0x01,0x0d,0xb8,0xff,0xff,0,0,0,0,0,0,0,0,0,1},
		};
		const struct in6_addr route_target={
			.s6_addr={0x20,0x01,0x0d,0xb8,0xff,0xff,0,0,0,0,0,0,0,0,0,2},
		};
		net_device*resolved=NULL;
		struct in6_addr source={0},next_hop={0};
		bool address_added=ipv6_address_add(
			lo,&route_source,128,IPV6_ADDRESS_F_PERMANENT
		)==0;
		route=(ipv6_route_info){
			.destination=route_target,
			.source=route_source,
			.prefix_length=128,
			.metric=1,
			.flags=RTF_UP,
			.ifindex=lo->ifindex,
		};
		check(address_added,"add an explicit IPv6 route source");
		if(address_added){
			bool route_added=ipv6_route_add(&route)==0;
			check(route_added,"install a route with an explicit source");
			check(
				ipv6_address_delete(lo,&route_source)==0,
				"delete an IPv6 route source address"
			);
			if(route_added){
				check(
					ipv6_route_resolve(&route_target,lo->ifindex,&resolved,&source,&next_hop)==0&&resolved==lo&&
					ipv6_address_equal(&source,&loopback),
					"replace a stale preferred route source"
				);
				if(resolved)netdev_put(resolved);
				check(
					ipv6_route_delete(&route)==0,
					"remove the preferred-source route"
				);
			}
		}
	}
	{
		static const struct in6_addr route_source={
			.s6_addr={0x20,0x01,0x0d,0xb8,0,0x55,0,0,0,0,0,0,0,0,0,1},
		};
		static const struct in6_addr route_target={
			.s6_addr={0x20,0x01,0x0d,0xb8,0,0x55,0,0,0,0,0,0,0,0,0,2},
		};
		net_device*ref_dev=netdev_alloc(
			0,"nref60",&ipv6_ref_ops
		),*resolved=NULL;
		struct in6_addr source={0},next_hop={0};
		int delta=0;
		bool owned=false;
		bool registered=false,address_added=false;
		check(ref_dev!=NULL,"allocate an isolated IPv6 route fixture");
		if(ref_dev){
			ref_dev->type=ARPHRD_NONE;
			ref_dev->flags=NETDEV_F_MULTICAST;
			registered=netdev_register(ref_dev)==0;
			check(registered,"register an isolated IPv6 route fixture");
		}
		if(registered){
			address_added=ipv6_address_add(
				ref_dev,&route_source,64,IPV6_ADDRESS_F_PERMANENT
			)==0;
			check(address_added,"configure the IPv6 route source");
		}
		if(address_added){
			netdev_selftest_ref_probe_start(ref_dev);
			int route_error=ipv6_route_resolve(
				&route_target,ref_dev->ifindex,&resolved,
				&source,&next_hop
			);
			check(route_error==0,"resolve an isolated IPv6 route");
			delta=netdev_selftest_ref_probe_stop();
			owned=resolved==ref_dev&&delta==1&&
				ipv6_address_equal(&source,&route_source);
			check(
				owned,
				"acquire exactly one IPv6 route device reference"
			);
			if(!owned)log_error(
				"IPv6 lifetime mismatch: error=%d resolved=%p dev=%p "
				"delta=%d source_match=%d",
				route_error,(void*)resolved,(void*)ref_dev,delta,
				ipv6_address_equal(&source,&route_source)
			);
			if(resolved==ref_dev&&delta>0)
				while(delta--)netdev_put(resolved);
			check(
				ipv6_address_delete(ref_dev,&route_source)==0,
				"remove the IPv6 route source"
			);
		}
		if(registered)check(
			netdev_unregister(ref_dev)==0,
			"unregister the isolated IPv6 route fixture"
		);
		if(ref_dev)netdev_put(ref_dev);
	}
	check(
		socket_create_file(AF_INET6,SOCK_DGRAM|SOCK_NONBLOCK,0,&receiver)==0&&
		socket_create_file(AF_INET6,SOCK_DGRAM|SOCK_NONBLOCK,0,&sender)==0,
		"create IPv6 UDP sockets"
	);
	if(receiver&&sender){
		struct sockaddr_in6 in={
			.sin6_family=AF_INET6,
			.sin6_port=htons(39561),
			.sin6_addr=IN6ADDR_LOOPBACK_INIT,
		};
		socket_address destination={.length=sizeof(in)};
		socket_iovec send_iov={
			.base=(uintn_t)payload,
			.length=sizeof(payload),
		};
		socket_message send_message={
			.iov=&send_iov,
			.iov_count=1,
			.length=sizeof(payload),
			.has_name=true,
		};
		socket_iovec receive_iov={
			.base=(uintn_t)output,
			.length=sizeof(output),
		};
		socket_message receive_message={
			.iov=&receive_iov,
			.iov_count=1,
			.length=sizeof(output),
			.flags=MSG_DONTWAIT,
		};
		memcpy(destination.data,&in,sizeof(in));
		send_message.name=destination;
		check(
			socket_bind(socket_from_file(receiver),&destination)==0,
			"bind an IPv6 UDP loopback socket"
		);
		check(
			socket_sendmsg(socket_from_file(sender),&send_message,&sent)==0&&sent==sizeof(payload),
			"send an IPv6 UDP loopback datagram"
		);
		check(
			socket_recvmsg(socket_from_file(receiver),&receive_message,&received)==0&&received==sizeof(payload)&&!memcmp(output,payload,sizeof(payload)),
			"receive an IPv6 UDP loopback datagram"
		);
		if(lo){
			struct ipv6_test_udp_wire{
				struct udphdr header;
				uint8_t data[sizeof(payload)];
			}__attribute__((packed))udp_wire;
			uint8_t hop_after_fragment[8]={IPPROTO_UDP,0};
			memzero(&udp_wire,sizeof(udp_wire));
			udp_wire.header.source=htons(40000);
			udp_wire.header.dest=in.sin6_port;
			udp_wire.header.len=htons(sizeof(udp_wire));
			memcpy(udp_wire.data,payload,sizeof(payload));
			udp_wire.header.check=ipv6_test_protocol_checksum(
				&loopback,&loopback,IPPROTO_UDP,&udp_wire,sizeof(udp_wire)
			);
			if(!udp_wire.header.check)udp_wire.header.check=UINT16_MAX;
			check(
				ipv6_test_fragment_receive(
					lo,&loopback,&loopback,UINT32_C(0x12345678),IPPROTO_UDP,
					16,false,(const uint8_t*)&udp_wire+16,sizeof(udp_wire)-16
				)==0&&
				ipv6_test_fragment_receive(
					lo,&loopback,&loopback,UINT32_C(0x12345678),IPPROTO_UDP,
					0,true,&udp_wire,16
				)==0,
				"reassemble out-of-order IPv6 fragments"
			);
			memzero(output,sizeof(output)),received=0;
			check(
				socket_recvmsg(socket_from_file(receiver),&receive_message,&received)==0&&received==sizeof(payload)&&
				!memcmp(output,payload,sizeof(payload)),
				"deliver one UDP datagram after fragment reassembly"
			);
			check(
				ipv6_test_fragment_receive(
					lo,&loopback,&loopback,UINT32_C(0x23456789),IPPROTO_UDP,
					0,true,&udp_wire,16
				)==0&&
				ipv6_test_fragment_receive(
					lo,&loopback,&loopback,UINT32_C(0x23456789),IPPROTO_UDP,
					8,false,(const uint8_t*)&udp_wire+8,sizeof(udp_wire)-8
				)==EPROTO,
				"reject and discard overlapping IPv6 fragments"
			);
			check(
				ipv6_test_fragment_receive(
					lo,&loopback,&loopback,UINT32_C(0x3456789a),IPPROTO_HOPOPTS,
					0,false,hop_after_fragment,sizeof(hop_after_fragment)
				)==EPROTO,
				"reject a Hop-by-Hop header after Fragment"
			);
		}
		check(
			socket_connect(socket_from_file(sender),&destination,0)==0,
			"connect an IPv6 UDP socket for PTB feedback"
		);
		if(lo&&ipv6_pmtu_selftest(sender,lo,&in)!=0)failed++;
	}
	if(ipv6_raw_socket_selftest()!=0)failed++;
	if(sender)file_unref(sender);
	if(receiver)file_unref(receiver);
	if(lo)netdev_put(lo);
	if(dev)netdev_put(dev);
	#undef check
	return failed?EIO:0;
}
