/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include<defines.h>
#include<errno.h>
#include<string.h>
#include<sys/socket.h>
#include<kernel/core/initdata.h>
#include<kernel/core/sections.h>
#include<kernel/core/log.h>
#include<kernel/net/can.h>
#include<kernel/net/socket.h>

static const socket_operations can_raw_operations={
	.release=can_raw_release,
	.bind=can_raw_bind,
	.getname=can_raw_getname,
	.sendmsg=can_raw_sendmsg,
	.recvmsg=can_raw_recvmsg,
	.setsockopt=can_raw_setsockopt,
	.getsockopt=can_raw_getsockopt,
	.poll=can_raw_poll,
};

static int can_family_create(socket*sock,int protocol){
	int r;
	if(!sock||sock->type!=SOCK_RAW)RET(ESOCKTNOSUPPORT);
	r=can_raw_socket_create(sock,protocol);
	if(!r)sock->ops=&can_raw_operations;
	return r;
}

static socket_family can_family={
	.family=AF_CAN,
	.create=can_family_create,
};
REGISTER_SOCKET_FAMILY(can_family);

static void can_init(void){
	int r=can_register_packet_handler();
	if(r&&r!=EEXIST)log_warn("register CAN packet handler failed: %s",strerror(r));
}
KERNEL_CONSTRUCTOR(can_init);
