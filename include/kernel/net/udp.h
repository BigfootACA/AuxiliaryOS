/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef _KERNEL_UDP_H
#define _KERNEL_UDP_H
#include<defines.h>
#include<stddef.h>
#include<stdint.h>
#include<sys/socket.h>
#include<kernel/net/inet.h>

#ifdef __cplusplus
extern "C"{
#endif

typedef struct socket socket;
typedef struct inet_packet_info inet_packet_info;
typedef struct net_device net_device;

typedef struct udp_socket_info{
	inet_flow flow;
	uint64_t inode;
	uintptr_t pointer;
	pid_t pid;
	uid_t uid;
	unsigned bucket;
	unsigned refcount;
	unsigned drops;
	size_t transmit_queue;
	size_t receive_queue;
	uint8_t state;
}udp_socket_info;

extern int udp_socket_create(socket*sock,int protocol);
/* Callback runs under the receive queue lock and must not sleep. */
extern void udp_set_data_ready(socket*sock,void(*ready)(void*),void*data);
extern int udp_receive(
	const inet_packet_info*info,const void*payload,size_t length
);
extern bool udp_multicast_joined(
	net_device*dev,const inet_address*group
);
extern int udp_socket_snapshot(
	sa_family_t family,udp_socket_info*out,size_t capacity,
	size_t*written,size_t*total
);

#ifdef __cplusplus
}
#endif
#endif
