/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef _KERNEL_NET_CAN_H
#define _KERNEL_NET_CAN_H
#include<defines.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<list.h>
#include<linux/can.h>
#include<linux/can/raw.h>
#include<kernel/core/spinlock.h>
#include<kernel/net/netdevice.h>
#include<kernel/net/socket.h>
#include<kernel/task/poll.h>
#include<kernel/task/sync.h>

#define CAN_NET_PROTOCOL 0x000cU
#define CAN_SOCKET_QUEUE_MAX 64U

typedef struct can_raw_filter can_raw_filter;
typedef struct can_raw_packet can_raw_packet;
typedef struct can_raw_endpoint can_raw_endpoint;

struct can_raw_filter{
	struct can_filter filter;
};

struct can_raw_packet{
	list node;
	struct sockaddr_can address;
	size_t length;
	bool outgoing;
	bool own;
	uint8_t data[CANFD_MTU];
};

struct can_raw_endpoint{
	spinlock lock;
	mutex receive_lock;
	wait_queue read_wait;
	list_queue receive;
	list_queue free_packets;
	socket*owner;
	can_raw_endpoint*next;
	net_device*bound_dev;
	can_raw_filter*filters;
	size_t filter_count;
	size_t receive_count;
	unsigned users;
	uint32_t ifindex;
	uint32_t error_filter;
	bool loopback;
	bool recv_own_msgs;
	bool fd_frames;
	bool join_filters;
	bool bound;
	bool closed;
	can_raw_packet packets[CAN_SOCKET_QUEUE_MAX];
};

/*
 * From an interrupt handler too: the frame is copied and handed to the
 * packet handlers in task context, as their locks do not mask interrupts.
 */
extern int can_receive(
	net_device*dev,const void*frame,size_t length
);
extern int can_receive_outgoing(
	net_device*dev,const void*frame,size_t length,void*origin
);
extern int can_register_packet_handler(void);
extern int can_raw_release(socket*sock);
extern int can_raw_bind(socket*sock,const socket_address*address);
extern int can_raw_getname(socket*sock,socket_address*address,bool peer);
extern int can_raw_sendmsg(socket*sock,socket_message*message,size_t*sent);
extern int can_raw_recvmsg(socket*sock,socket_message*message,size_t*received);
extern uint32_t can_raw_poll(socket*sock,poll_table*table);
extern int can_raw_setsockopt(
	socket*sock,int level,int option,const socket_buffer*value
);
extern int can_raw_getsockopt(
	socket*sock,int level,int option,socket_buffer*value,socklen_t*length
);
extern int can_raw_socket_create(socket*sock,int protocol);

#endif
