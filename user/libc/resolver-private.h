/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _RESOLVER_PRIVATE_H
#define _RESOLVER_PRIVATE_H

#include<stddef.h>
#include<stdint.h>
#include<sys/socket.h>

#define RESOLVER_DNS_PATH "/system/network/Dns"
#define RESOLVER_BUS_TIMEOUT_MS 5000

extern int resolver_bus_query(const char*name,int class_,int type,
	unsigned char*answer,int answer_length);
extern int resolver_bus_config(int*configured4,int*configured6);
extern int resolver_wire_query(const char*name,int class_,int type,
	unsigned char*answer,int answer_length,
	const struct sockaddr_storage*server,struct sockaddr_storage*used_server);

#endif
