/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * AF_PACKET socket family registration.
 */

#define TAG "packet-family"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<string.h>
#include<sys/socket.h>
#include<netinet/in.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/net/socket.h>
#include<kernel/ns/capable.h>
#include<kernel/task/task.h>
#include "packet.h"

static const socket_operations packet_operations={
	.release=packet_release,
	.bind=packet_bind,
	.getname=packet_getname,
	.sendmsg=packet_sendmsg,
	.recvmsg=packet_recvmsg,
	.setsockopt=packet_setsockopt,
	.getsockopt=packet_getsockopt,
	.poll=packet_poll,
};

static bool packet_allowed(void){
	task*t=task_current();
	// kernel code creates sockets without a user to judge
	if(!t||!t->mm)return true;
	/* usersns: namespace-local; packet sockets belong to the net namespace. */
	return ns_capable(NULL,NS_CAP_NET_RAW);
}

static int packet_create(socket*sock,int protocol){
	packet_endpoint*endpoint;
	if(!sock)RET(EINVAL);
	if(sock->type!=SOCK_DGRAM&&sock->type!=SOCK_RAW)RET(ESOCKTNOSUPPORT);
	if(!packet_allowed())RET(EPERM);
	endpoint=packet_endpoint_new(sock,(uint8_t)sock->type,ntohs((uint16_t)protocol));
	if(!endpoint)return errno?:ENOMEM;
	sock->private=endpoint;
	sock->ops=&packet_operations;
	return 0;
}

static socket_family packet_family={
	.family=AF_PACKET,
	.create=packet_create,
};
REGISTER_SOCKET_FAMILY(packet_family);

static void packet_init(void){
	int r=packet_endpoint_register_notifier();
	if(r&&r!=EEXIST)log_warn("register packet netdev notifier failed: %s",strerror(r));
	r=packet_receive_register();
	if(r&&r!=EEXIST)log_warn("register packet socket handler failed: %s",strerror(r));
}
KERNEL_CONSTRUCTOR(packet_init);
