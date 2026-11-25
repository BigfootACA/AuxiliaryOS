/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_NET_NET_NAMESPACE_H
#define _KERNEL_NET_NET_NAMESPACE_H
#include<defines.h>
#include<stdint.h>
#include<stdbool.h>

typedef struct net net;
struct ns_common;

struct net{
	struct ns_common*user_ns;
	uint16_t unprivileged_port_start;
};

extern net*net_initial(void);
extern net*net_current(void);
extern bool net_port_requires_bind_service(const net*ns,uint16_t port);

#endif
