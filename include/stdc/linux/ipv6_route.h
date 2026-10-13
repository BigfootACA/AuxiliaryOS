/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _LINUX_IPV6_ROUTE_H
#define _LINUX_IPV6_ROUTE_H
#include<stdint.h>
#include<netinet/in.h>

#define RTF_DEFAULT    0x00010000U
#define RTF_ALLONLINK  0x00020000U
#define RTF_ADDRCONF   0x00040000U
#define RTF_PREFIX_RT  0x00080000U
#define RTF_ANYCAST    0x00100000U
#define RTF_NONEXTHOP  0x00200000U
#define RTF_EXPIRES    0x00400000U
#define RTF_ROUTEINFO  0x00800000U
#define RTF_CACHE      0x01000000U
#define RTF_FLOW       0x02000000U
#define RTF_POLICY     0x04000000U
#define RTF_LOCAL      0x80000000U

struct in6_rtmsg{
	struct in6_addr rtmsg_dst;
	struct in6_addr rtmsg_src;
	struct in6_addr rtmsg_gateway;
	uint32_t rtmsg_type;
	uint16_t rtmsg_dst_len;
	uint16_t rtmsg_src_len;
	uint32_t rtmsg_metric;
	unsigned long rtmsg_info;
	uint32_t rtmsg_flags;
	int rtmsg_ifindex;
};

#define IP6_RT_PRIO_USER     1024
#define IP6_RT_PRIO_ADDRCONF 256

#endif
