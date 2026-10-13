/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef _KERNEL_TESTS_NETWORK_IPV6_SELFTEST_PRIVATE_H
#define _KERNEL_TESTS_NETWORK_IPV6_SELFTEST_PRIVATE_H

#include<defines.h>
#include<assert.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<netinet/in.h>
#include<kernel/fs/filesystem.h>
#include<kernel/net/netdevice.h>

typedef struct ipv6_test_netdev_state{
	unsigned transmitted;
}ipv6_test_netdev_state;

extern const net_device_ops ipv6_test_netdev_ops;
extern int ipv6_selftest(void);
extern int ipv6_pmtu_selftest(file*sender,net_device*lo,const struct sockaddr_in6*peer);
extern int ipv6_raw_socket_selftest(void);
extern uint16_t ipv6_test_protocol_checksum(const struct in6_addr*source,const struct in6_addr*destination,uint8_t protocol,const void*data,size_t length);
extern uint16_t ipv6_test_checksum(const struct in6_addr*source,const struct in6_addr*destination,const void*data,size_t length);
extern int ipv6_test_fragment_receive(
	net_device*dev,const struct in6_addr*source,const struct in6_addr*destination,uint32_t identification,
	uint8_t protocol,size_t offset,bool more,const void*data,size_t length
);
extern void ipv6_test_store_be32(void*destination,uint32_t value);

#endif
