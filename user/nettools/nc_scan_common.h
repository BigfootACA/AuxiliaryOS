/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef NETTOOLS_NC_SCAN_COMMON_H
#define NETTOOLS_NC_SCAN_COMMON_H

#include"nettools.h"
#include<netdb.h>
#include<time.h>

static inline uint64_t net_target_now_ms(void){
	struct timespec ts;
	if(clock_gettime(CLOCK_MONOTONIC,&ts)<0)return 0;
	return (uint64_t)ts.tv_sec*1000ULL+(uint64_t)ts.tv_nsec/1000000ULL;
}

static inline int net_target_timeout(uint64_t now,uint64_t deadline){
	uint64_t remaining;
	if(deadline<=now)return 0;
	remaining=deadline-now;
	return remaining>(uint64_t)INT_MAX?INT_MAX:(int)remaining;
}

static inline void net_target_resolver_errno(int error){
	if(error==EAI_AGAIN)errno=EAGAIN;
	else if(error==EAI_MEMORY)errno=ENOMEM;
	else if(error!=EAI_SYSTEM)errno=EINVAL;
}

static inline int net_target_resolve_ipv4(
	const char *text,bool numeric,uint32_t *address
){
	struct addrinfo hints={
		.ai_flags=numeric?AI_NUMERICHOST:0,
		.ai_family=AF_INET,
	},*result=NULL;
	int error=getaddrinfo(text,NULL,&hints,&result);
	if(error||!result||result->ai_addrlen<sizeof(struct sockaddr_in)){
		if(result)freeaddrinfo(result);
		net_target_resolver_errno(error);
		return -1;
	}
	*address=((struct sockaddr_in*)result->ai_addr)->sin_addr.s_addr;
	freeaddrinfo(result);
	return 0;
}

static inline int net_target_parse_port(
	const char *text,bool numeric,bool udp,bool allow_zero,uint16_t *port
){
	struct addrinfo hints={
		.ai_flags=AI_PASSIVE|(numeric?AI_NUMERICSERV:0),
		.ai_family=AF_INET,
		.ai_socktype=udp?SOCK_DGRAM:SOCK_STREAM,
		.ai_protocol=udp?IPPROTO_UDP:IPPROTO_TCP,
	},*result=NULL;
	uint32_t value;
	int error;
	if(net_parse_u32(text,&value,10)){
		if(value<=UINT16_MAX&&(allow_zero||value)){
			*port=(uint16_t)value;
			return 0;
		}
		errno=EINVAL;
		return -1;
	}
	error=getaddrinfo(NULL,text,&hints,&result);
	if(!error&&result&&result->ai_addrlen>=sizeof(struct sockaddr_in)){
		*port=ntohs(((struct sockaddr_in*)result->ai_addr)->sin_port);
		freeaddrinfo(result);
		if(*port||allow_zero)return 0;
	}else if(result)freeaddrinfo(result);
	net_target_resolver_errno(error);
	return -1;
}

static inline const char *net_target_service_name(uint16_t port){
	static char service[NI_MAXSERV];
	struct sockaddr_in address={
		.sin_family=AF_INET,.sin_port=htons(port),
	};
	if(getnameinfo(
		(const struct sockaddr*)&address,sizeof(address),NULL,0,
		service,sizeof(service),0
	)==0){
		const char *at=service;
		while(*at>='0'&&*at<='9')at++;
		if(*service&&*at)return service;
	}
	return "unknown";
}

#endif
