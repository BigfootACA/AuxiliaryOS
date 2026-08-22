/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _NETINET_IN_H
#define _NETINET_IN_H
#include<stdint.h>
#include<sys/socket.h>

typedef uint32_t in_addr_t;
typedef uint16_t in_port_t;

struct in_addr{
	in_addr_t s_addr;
};

struct sockaddr_in{
	sa_family_t sin_family;
	in_port_t sin_port;
	struct in_addr sin_addr;
	unsigned char sin_zero[8];
};

#if __BYTE_ORDER__==__ORDER_LITTLE_ENDIAN__
static inline uint16_t htons(uint16_t value){return __builtin_bswap16(value);}
static inline uint16_t ntohs(uint16_t value){return __builtin_bswap16(value);}
static inline uint32_t htonl(uint32_t value){return __builtin_bswap32(value);}
static inline uint32_t ntohl(uint32_t value){return __builtin_bswap32(value);}
#else
static inline uint16_t htons(uint16_t value){return value;}
static inline uint16_t ntohs(uint16_t value){return value;}
static inline uint32_t htonl(uint32_t value){return value;}
static inline uint32_t ntohl(uint32_t value){return value;}
#endif

#define INET_ADDRSTRLEN 16

#define INADDR_ANY       ((in_addr_t)0x00000000)
#define INADDR_BROADCAST ((in_addr_t)0xffffffff)
#define INADDR_NONE      ((in_addr_t)0xffffffff)
#define INADDR_LOOPBACK  ((in_addr_t)0x7f000001)

#define IN_CLASSA(a) ((((uint32_t)(a))&0x80000000U)==0)
#define IN_CLASSB(a) ((((uint32_t)(a))&0xc0000000U)==0x80000000U)
#define IN_CLASSC(a) ((((uint32_t)(a))&0xe0000000U)==0xc0000000U)
#define IN_MULTICAST(a) ((((uint32_t)(a))&0xf0000000U)==0xe0000000U)

#define IPPROTO_IP   0
#define IPPROTO_ICMP 1
#define IPPROTO_IGMP 2
#define IPPROTO_IPIP 4
#define IPPROTO_TCP  6
#define IPPROTO_UDP  17
#define IPPROTO_RAW  255

#define SOL_IP 0
#define IP_TOS 1
#define IP_TTL 2
#define IP_HDRINCL 3
#define IP_PKTINFO 8
#define IP_MTU_DISCOVER 10
#define IP_RECVTTL 12
#define IP_RECVTOS 13
#define IP_MTU 14
#define IP_UNICAST_IF 50

struct in_pktinfo{
	int ipi_ifindex;
	struct in_addr ipi_spec_dst;
	struct in_addr ipi_addr;
};

#endif
