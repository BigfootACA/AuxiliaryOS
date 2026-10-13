/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Loopback IPv4 and ICMP self-tests.
 */

#define TAG "network-selftest"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<string.h>
#include<sys/socket.h>
#include<netinet/in.h>
#include<netinet/ip.h>
#include<netinet/ip_icmp.h>
#include<kernel/fs/filesystem.h>
#include<kernel/net/ipv4.h>
#include<kernel/net/netdevice.h>
#include<kernel/net/socket.h>
#include"network-selftest-private.h"

int network_selftest_loopback(void){
	net_device*loop=NULL;
	file*icmp_file=NULL;
	char output[64]={0};
	int failed=0;
	#define check(condition,message) NETWORK_SELFTEST_CHECK(failed,condition,message)

	loop=netdev_get_by_name("lo");
	check(loop!=NULL,"register the loopback interface");
	if(loop){
		net_device_info loop_info;
		ipv4_address_info loop_address;
		check(
			netdev_get_info(loop,&loop_info)==0&&has_bit(loop_info.flags,NETDEV_F_UP)&&has_bit(loop_info.flags,NETDEV_F_LOOPBACK),
			"bring loopback up"
		);
		check(
			ipv4_address_get(loop,&loop_address)==0&&loop_address.address==htonl(INADDR_LOOPBACK)&&loop_address.netmask==htonl(0xff000000U),
			"configure loopback IPv4 address"
		);
	}
	check(
		socket_create_file(AF_INET,SOCK_RAW|SOCK_NONBLOCK,IPPROTO_ICMP,&icmp_file)==0,
		"create a loopback ICMP socket"
	);
	if(icmp_file){
		struct icmphdr echo={
			.type=ICMP_ECHO,
			.code=0,
			.un.echo={
				.id=htons(0x4e54),
				.sequence=htons(1),
			},
		};
		struct sockaddr_in destination_in={
			.sin_family=AF_INET,
			.sin_addr={.s_addr=htonl(INADDR_LOOPBACK)},
		};
		socket_address destination={.length=sizeof(destination_in)};
		size_t sent=0,received=0;
		memcpy(destination.data,&destination_in,sizeof(destination_in));
		echo.checksum=internet_checksum(&echo,sizeof(echo));
		check(socket_connect(socket_from_file(icmp_file),&destination,0)==0,"connect the loopback ICMP socket");
		check(file_write(icmp_file,&echo,sizeof(echo),&sent)==0&&sent==sizeof(echo),"send an ICMP echo request on loopback");
		memzero(output,sizeof(output));
		check(
			file_read(icmp_file,output,sizeof(output),&received)==0&&
			received>=sizeof(struct iphdr)+sizeof(struct icmphdr)&&((struct iphdr*)output)->daddr==htonl(INADDR_LOOPBACK),
			"receive the loopback ICMP request"
		);
		memzero(output,sizeof(output));
		received=0;
		check(
			file_read(icmp_file,output,sizeof(output),&received)==0&&received>=sizeof(struct iphdr)+sizeof(struct icmphdr)&&
			((struct icmphdr*)(output+sizeof(struct iphdr)))->type==ICMP_ECHOREPLY,
			"receive the loopback ICMP reply"
		);
		if(loop){
			struct{
				struct iphdr ip;
				struct icmphdr icmp;
			}packet={0};
			net_device_info before,after;
			packet.ip.version=IPVERSION,packet.ip.ihl=sizeof(packet.ip)/4;
			packet.ip.tot_len=htons(sizeof(packet));
			packet.ip.ttl=IPDEFTTL,packet.ip.protocol=IPPROTO_ICMP;
			packet.ip.saddr=packet.ip.daddr=htonl(INADDR_LOOPBACK);
			packet.icmp.type=ICMP_ECHOREPLY;
			packet.icmp.un.echo.id=htons(0x4e54);
			packet.icmp.un.echo.sequence=htons(2);
			packet.icmp.checksum=internet_checksum(&packet.icmp,sizeof(packet.icmp));
			packet.ip.check=internet_checksum(&packet.ip,sizeof(packet.ip));
			check(
				netdev_get_info(loop,&before)==0&&netdev_xmit(loop,&packet,sizeof(packet))==0&&netdev_get_info(loop,&after)==0&&
				after.stats.tx_packets==before.stats.tx_packets+1&&after.stats.rx_packets==before.stats.rx_packets+1,
				"transmit through the loopback device"
			);
			memzero(output,sizeof(output)),received=0;
			check(file_read(icmp_file,output,sizeof(output),&received)==0&&received==sizeof(packet),"deliver a packet sent through the loopback device");
		}
		file_unref(icmp_file),icmp_file=NULL;
	}
	if(loop)netdev_put(loop),loop=NULL;
	#undef check
	return failed?EIO:0;
}
