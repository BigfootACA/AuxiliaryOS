/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef _KERNEL_TESTS_NETWORK_NETWORK_SELFTEST_PRIVATE_H
#define _KERNEL_TESTS_NETWORK_NETWORK_SELFTEST_PRIVATE_H

#include<kernel/core/log.h>
typedef struct net_device net_device;

#define NETWORK_SELFTEST_CHECK(_failed,_condition,_message) do{ \
	if(!(_condition)){ \
		(_failed)++; \
		log_error("failed: %s",(_message)); \
	} \
}while(0)

extern int network_selftest_netdevice(void);
extern int network_selftest_checksum(void);
extern int network_selftest_gro(void);
extern int network_selftest_socket(void);
extern int network_selftest_loopback(void);
extern int network_selftest_ipv4(void);
extern int network_selftest_tcp(void);
extern int network_selftest_tcp_bind(void);
extern int network_selftest_vsock(void);
extern int network_selftest_udp_options(void);
extern int network_selftest_review_b6(void);

#endif
