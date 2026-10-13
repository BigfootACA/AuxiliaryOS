/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * IPv6 raw-socket regression tests.
 */

#define TAG "ipv6-selftest"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<string.h>
#include<sys/socket.h>
#include<netinet/in.h>
#include<netinet/icmp6.h>
#include<kernel/fs/filesystem.h>
#include<kernel/core/log.h>
#include<kernel/net/socket.h>
#include"ipv6-selftest-private.h"

int ipv6_raw_socket_selftest(void){
	file*icmp_file=NULL;
	unsigned failed=0;
	size_t sent=0,received=0;
	char output[64]={0};
	struct icmp6_hdr echo={
		.icmp6_type=ICMP6_ECHO_REQUEST,
		.icmp6_id=htons(0x3654),
		.icmp6_seq=htons(1),
	};
	struct sockaddr_in6 in={
		.sin6_family=AF_INET6,
		.sin6_addr=IN6ADDR_LOOPBACK_INIT,
	};
	socket_address destination={.length=sizeof(in)};
	#define check(expr,desc) do{ \
		if(!(expr)){ \
			log_error("FAIL: %s",desc); \
			failed++; \
		} \
	}while(0)

	check(
		socket_create_file(AF_INET6,SOCK_RAW|SOCK_NONBLOCK,IPPROTO_ICMPV6,&icmp_file)==0,
		"create an ICMPv6 raw socket"
	);
	if(icmp_file){
		memcpy(destination.data,&in,sizeof(in));
		check(
			socket_connect(socket_from_file(icmp_file),&destination,0)==0,
			"connect an ICMPv6 loopback socket"
		);
		check(
			file_write(icmp_file,&echo,sizeof(echo),&sent)==0&&sent==sizeof(echo),
			"send an ICMPv6 echo request"
		);
		memzero(output,sizeof(output)),received=0;
		check(
			file_read(icmp_file,output,sizeof(output),&received)==0&&received==sizeof(echo)&&
			((struct icmp6_hdr*)output)->icmp6_type==ICMP6_ECHO_REQUEST,
			"receive the ICMPv6 echo request"
		);
		memzero(output,sizeof(output)),received=0;
		check(
			file_read(icmp_file,output,sizeof(output),&received)==0&&received==sizeof(echo)&&
			((struct icmp6_hdr*)output)->icmp6_type==ICMP6_ECHO_REPLY,
			"receive the ICMPv6 echo reply"
		);
	}
	if(icmp_file)file_unref(icmp_file);
	#undef check
	return failed?EIO:0;
}
