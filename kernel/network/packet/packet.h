/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef _KERNEL_NETWORK_PACKET_H
#define _KERNEL_NETWORK_PACKET_H
#include<defines.h>
#include<assert.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<linux/if_packet.h>
#include<linux/filter.h>
#include<kernel/core/atomic.h>
#include<kernel/net/netdevice.h>
#include<kernel/net/socket.h>
#include<kernel/task/poll.h>

#define PACKET_SOCKET_MAX 64U
#define PACKET_SOCKET_BUFFER (64U*1024U)
#define PACKET_RECORD_ALIGN (sizeof(uintn_t)-1U)
#define PACKET_FILTER_MAX 256U

typedef struct packet_endpoint packet_endpoint;
typedef struct packet_membership packet_membership;

typedef struct packet_record{
	struct sockaddr_ll address;
	uint32_t length;
	uint16_t network_offset;
	uint8_t checksum_state;
	uint8_t reserved[3];
}packet_record;

struct packet_membership{
	packet_membership*next;
	net_device*dev;
	struct packet_mreq request;
	unsigned refs;
};

struct packet_endpoint{
	atomic_t refs;
	spinlock lock;
	mutex receive_lock;
	mutex control_lock;
	wait_queue read_wait;
	socket*owner;
	packet_endpoint*next;
	packet_membership*memberships;
	net_device*bound_dev;
	uint8_t*receive_buffer;
	size_t receive_head;
	size_t receive_tail;
	size_t receive_used;
	uint32_t ifindex;
	uint16_t protocol;
	uint8_t type;
	uint8_t version;
	uint32_t packets;
	uint32_t drops;
	uint32_t copy_threshold;
	uint32_t reserve;
	struct sock_filter filter[PACKET_FILTER_MAX];
	uint16_t filter_len;
	bool auxdata;
	bool origdev;
	bool loss;
	bool ignore_outgoing;
	bool qdisc_bypass;
	bool closed;
};

extern uint32_t packet_membership_flag(unsigned short type);
extern size_t packet_record_size(size_t length);
extern void packet_ring_copy_out(const packet_endpoint*endpoint,size_t offset,void*out,size_t length);
extern packet_endpoint*packet_endpoint_get(packet_endpoint*endpoint);
extern void packet_endpoint_put(packet_endpoint*endpoint);
extern packet_endpoint*packet_endpoint_new(socket*owner,uint8_t type,uint16_t protocol);
extern void packet_endpoint_remove(packet_endpoint*endpoint);
extern int packet_endpoint_register_notifier(void);
extern int packet_receive_register(void);

extern int packet_release(socket*sock);
extern int packet_bind(socket*sock,const socket_address*address);
extern int packet_getname(socket*sock,socket_address*address,bool peer);
extern int packet_sendmsg(socket*sock,socket_message*message,size_t*sent);
extern int packet_recvmsg(socket*sock,socket_message*message,size_t*received);
extern uint32_t packet_poll(socket*sock,poll_table*table);
extern int packet_setsockopt(socket*sock,int level,int option,const socket_buffer*value);
extern int packet_getsockopt(socket*sock,int level,int option,socket_buffer*value,socklen_t*length);

#endif
