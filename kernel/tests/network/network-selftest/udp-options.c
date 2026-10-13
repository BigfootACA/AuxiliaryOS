/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "network-selftest"
#include<errno.h>
#include<netinet/in.h>
#include<netinet/udp.h>
#include<sys/socket.h>
#include<kernel/fs/filesystem.h>
#include<kernel/net/inet.h>
#include<kernel/net/socket.h>
#include<kernel/net/udp.h>
#include"network-selftest-private.h"

int network_selftest_udp_options(void){
	file*ipv6=NULL,*ipv4=NULL;
	socket_buffer option;
	socklen_t length;
	int value=0,failed=0;
	#define check(condition,message) NETWORK_SELFTEST_CHECK(failed,condition,message)
	check(
		socket_create_file(AF_INET6,SOCK_DGRAM|SOCK_NONBLOCK,0,&ipv6)==0,
		"create an IPv6 UDP socket for checksum options"
	);
	if(ipv6){
		struct sockaddr_in6 local={
			.sin6_family=AF_INET6,
			.sin6_port=htons(42000),
		};
		socket_address local_address={.length=sizeof(local)};
		option=(socket_buffer){
			.address=(uintn_t)&value,
			.length=sizeof(value),
		};
		value=1;
		check(
			socket_setsockopt(
				socket_from_file(ipv6),SOL_UDP,UDP_NO_CHECK6_TX,&option
			)==0,
			"enable IPv6 UDP zero-checksum transmission"
		);
		value=0;
		length=sizeof(value);
		check(
			socket_getsockopt(
				socket_from_file(ipv6),SOL_UDP,UDP_NO_CHECK6_TX,&option,&length
			)==0&&value==1&&length==sizeof(value),
			"read IPv6 UDP zero-checksum transmission state"
		);
		value=1;
		check(
			socket_setsockopt(
				socket_from_file(ipv6),SOL_UDP,UDP_NO_CHECK6_RX,&option
			)==0,
			"enable IPv6 UDP zero-checksum reception"
		);
		value=0;
		length=sizeof(value);
		check(
			socket_getsockopt(
				socket_from_file(ipv6),SOL_UDP,UDP_NO_CHECK6_RX,&option,&length
			)==0&&value==1&&length==sizeof(value),
			"read IPv6 UDP zero-checksum reception state"
		);
		local.sin6_addr.s6_addr[15]=1;
		memcpy(local_address.data,&local,sizeof(local));
		check(
			socket_bind(socket_from_file(ipv6),&local_address)==0,
			"bind an IPv6 UDP socket for zero-checksum receive"
		);
		{
			struct udphdr header={
				.source=htons(42001),
				.dest=htons(42000),
				.len=htons(sizeof(header)),
			};
			inet_packet_info info={0};
			uint8_t byte=0;
			socket_iovec iov={.base=(uintn_t)&byte,.length=sizeof(byte)};
			socket_message message={
				.iov=&iov,
				.iov_count=1,
				.length=sizeof(byte),
				.flags=MSG_DONTWAIT,
			};
			size_t received=0;
			inet_address_set_ipv6(&info.source,local.sin6_addr.s6_addr);
			inet_address_set_ipv6(&info.destination,local.sin6_addr.s6_addr);
			check(
				udp_receive(&info,&header,sizeof(header))==0&&
				socket_recvmsg(socket_from_file(ipv6),&message,&received)==0&&
				received==0,
				"receive an IPv6 UDP datagram without a checksum when enabled"
			);
		}
		file_unref(ipv6);
	}
	check(
		socket_create_file(AF_INET,SOCK_DGRAM|SOCK_NONBLOCK,0,&ipv4)==0,
		"create an IPv4 UDP socket for checksum option rejection"
	);
	if(ipv4){
		option=(socket_buffer){
			.address=(uintn_t)&value,
			.length=sizeof(value),
		};
		check(
			socket_setsockopt(
				socket_from_file(ipv4),SOL_UDP,UDP_NO_CHECK6_TX,&option
			)==ENOPROTOOPT,
			"reject IPv6 UDP checksum options on IPv4 sockets"
		);
		check(
			socket_setsockopt(
				socket_from_file(ipv4),SOL_UDP,UDP_NO_CHECK6_RX,&option
			)==ENOPROTOOPT,
			"reject IPv6 UDP checksum reception options on IPv4 sockets"
		);
		file_unref(ipv4);
	}
	#undef check
	return failed?EIO:0;
}
