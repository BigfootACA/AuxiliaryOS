/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_TCP_H
#define _KERNEL_TCP_H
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

typedef struct tcp_socket_info{
	inet_flow flow;
	uint64_t inode;
	uintptr_t pointer;
	pid_t pid;
	uid_t uid;
	unsigned refcount;
	unsigned timeout;
	unsigned rto;
	unsigned ack_timeout;
	unsigned quickack;
	unsigned congestion_window;
	int64_t slow_start_threshold;
	uint64_t timer_expires_ms;
	size_t transmit_queue;
	size_t receive_queue;
	unsigned retransmits;
	uint8_t state;
	uint8_t timer_active;
}tcp_socket_info;

extern int tcp_socket_create(socket*sock,int protocol);
extern int tcp_receive(
	const inet_packet_info*info,const void*payload,size_t length
);
extern int tcp_socket_snapshot(
	sa_family_t family,tcp_socket_info*out,size_t capacity,
	size_t*written,size_t*total
);

#ifdef __cplusplus
}
#endif
#endif
