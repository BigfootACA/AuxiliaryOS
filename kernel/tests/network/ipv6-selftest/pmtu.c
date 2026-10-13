/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * IPv6 path-MTU regression tests.
 */

#define TAG "ipv6-selftest"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<string.h>
#include<sys/socket.h>
#include<poll.h>
#include<netinet/in.h>
#include<netinet/icmp6.h>
#include<netinet/udp.h>
#include<linux/if_ether.h>
#include<linux/ipv6.h>
#include<kernel/core/log.h>
#include<kernel/net/inet.h>
#include<kernel/net/ipv6.h>
#include<kernel/net/netdevice.h>
#include<kernel/net/socket.h>
#include"ipv6-selftest-private.h"

int ipv6_pmtu_selftest(file*sender,net_device*lo,const struct sockaddr_in6*peer){
	static const struct in6_addr loopback=IN6ADDR_LOOPBACK_INIT;
	struct ipv6_test_ptb_packet{
		struct ipv6hdr outer;
		struct icmp6_hdr icmp;
		struct ipv6hdr embedded;
		struct udphdr udp;
	}packet;
	struct sockaddr_in6 local_in;
	socket_address local={.length=sizeof(local_in)};
	socket_buffer option;
	socklen_t option_length=sizeof(int);
	inet_flow flow;
	inet_route path;
	int socket_error=0;
	uint32_t events;
	unsigned failed=0;
	size_t sent=0;
	uint8_t oversized[IPV6_MIN_MTU-40U-sizeof(struct udphdr)+1U]={0};
	socket_iovec oversized_iov={
		.base=(uintn_t)oversized,
		.length=sizeof(oversized),
	};
	socket_message oversized_message={
		.iov=&oversized_iov,
		.iov_count=1,
		.length=sizeof(oversized),
	};
	#define check(expr,desc) do{ \
		if(!(expr)){ \
			log_error("FAIL: %s",desc); \
			failed++; \
		} \
	}while(0)

	memzero(&local_in,sizeof(local_in));
	check(
		socket_getname(socket_from_file(sender),&local,false)==0&&local.length==sizeof(local_in),
		"query the connected IPv6 UDP source tuple"
	);
	memcpy(&local_in,local.data,sizeof(local_in));
	memzero(&packet,sizeof(packet));
	packet.outer.version=6;
	packet.outer.payload_len=htons(sizeof(packet)-sizeof(packet.outer));
	packet.outer.nexthdr=IPPROTO_ICMPV6;
	packet.outer.hop_limit=64;
	packet.outer.saddr=loopback,packet.outer.daddr=loopback;
	packet.icmp.icmp6_type=ICMP6_PACKET_TOO_BIG;
	packet.icmp.icmp6_mtu=htonl(1200);
	packet.embedded.version=6;
	packet.embedded.payload_len=htons(1408);
	packet.embedded.nexthdr=IPPROTO_UDP;
	packet.embedded.hop_limit=64;
	packet.embedded.saddr=local_in.sin6_addr;
	packet.embedded.daddr=peer->sin6_addr;
	packet.udp.source=local_in.sin6_port;
	packet.udp.dest=peer->sin6_port;
	packet.udp.len=htons(1408);
	packet.icmp.icmp6_cksum=ipv6_test_checksum(
		&loopback,&loopback,&packet.icmp,
		sizeof(packet)-sizeof(packet.outer)
	);
	check(
		netdev_receive(lo,ETH_P_IPV6,&packet,sizeof(packet))==0,
		"accept a valid ICMPv6 Packet Too Big message"
	);
	option=(socket_buffer){
		.address=(uintn_t)&socket_error,
		.length=sizeof(socket_error),
	};
	check(
		socket_getsockopt(socket_from_file(sender),SOL_SOCKET,SO_ERROR,&option,&option_length)==0&&socket_error==EMSGSIZE,
		"propagate Packet Too Big to the UDP socket"
	);
	packet.icmp.icmp6_type=ICMP6_DST_UNREACH;
	packet.icmp.icmp6_code=ICMP6_DST_UNREACH_NOPORT;
	/*
	 * The helper sums the buffer as given, so the previous message's checksum
	 * has to go before a new one is computed over the same packet.
	 */
	packet.icmp.icmp6_cksum=0;
	packet.icmp.icmp6_cksum=ipv6_test_checksum(
		&loopback,&loopback,&packet.icmp,
		sizeof(packet)-sizeof(packet.outer)
	);
	check(
		netdev_receive(lo,ETH_P_IPV6,&packet,sizeof(packet))==0&&
		has_bit(file_poll(sender,NULL),POLLERR),
		"report an IPv6 ICMP port error through UDP poll"
	);
	option_length=sizeof(socket_error);
	check(
		socket_getsockopt(socket_from_file(sender),SOL_SOCKET,SO_ERROR,&option,&option_length)==0&&socket_error==ECONNREFUSED,
		"deliver an IPv6 ICMP port error through UDP SO_ERROR"
	);
	events=file_poll(sender,NULL);
	check(!has_bit(events,POLLERR),"clear IPv6 UDP poll error after SO_ERROR");
	memzero(&flow,sizeof(flow));
	inet_address_set_ipv6(&flow.local.address,local_in.sin6_addr.s6_addr);
	inet_address_set_ipv6(&flow.remote.address,peer->sin6_addr.s6_addr);
	flow.local.port=local_in.sin6_port,flow.remote.port=peer->sin6_port;
	check(
		inet_flow_route(&flow,&path,false)==0&&path.path_mtu==IPV6_MIN_MTU,
		"cache the clamped IPv6 path MTU"
	);
	check(
		socket_sendmsg(socket_from_file(sender),&oversized_message,&sent)==EMSGSIZE&&sent==0,
		"enforce the learned PMTU on later UDP sends"
	);
	#undef check
	return failed?EIO:0;
}
