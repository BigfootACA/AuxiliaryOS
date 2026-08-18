/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef _KERNEL_TESTS_NETWORK_DUALSTACK_SELFTEST_PRIVATE_H
#define _KERNEL_TESTS_NETWORK_DUALSTACK_SELFTEST_PRIVATE_H

#include<defines.h>
#include<assert.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<sys/socket.h>
#include<netinet/in.h>
#include<kernel/net/socket.h>

extern void dualstack_address4(socket_address*address,uint32_t ipv4,in_port_t port);
extern void dualstack_address6(socket_address*address,const struct in6_addr*ipv6,in_port_t port);
extern void dualstack_address_unspec(socket_address*address);
extern void dualstack_address_mapped(socket_address*address,uint32_t ipv4,in_port_t port);
extern in_port_t dualstack_address_port(const socket_address*address);
extern bool dualstack_address_is_mapped(const socket_address*address,uint32_t ipv4);
extern bool dualstack_mapped_pktinfo_valid(const void*control,size_t length,uint32_t ipv4);
extern int dualstack_v6only_set(socket*sock,int enabled);
extern int dualstack_v6only_get(socket*sock,int*enabled);

#endif
