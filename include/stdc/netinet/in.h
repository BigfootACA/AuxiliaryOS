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

struct in6_addr{
	union{
		uint8_t u6_addr8[16];
		uint16_t u6_addr16[8];
		uint32_t u6_addr32[4];
	}in6_u;
};

#define s6_addr   in6_u.u6_addr8
#define s6_addr16 in6_u.u6_addr16
#define s6_addr32 in6_u.u6_addr32

struct sockaddr_in6{
	sa_family_t sin6_family;
	in_port_t sin6_port;
	uint32_t sin6_flowinfo;
	struct in6_addr sin6_addr;
	uint32_t sin6_scope_id;
};

struct ip_mreq{
	struct in_addr imr_multiaddr;
	struct in_addr imr_interface;
};

struct ip_mreqn{
	struct in_addr imr_multiaddr;
	struct in_addr imr_address;
	int imr_ifindex;
};

struct ipv6_mreq{
	struct in6_addr ipv6mr_multiaddr;
	int ipv6mr_ifindex;
};

#define ipv6mr_acaddr ipv6mr_multiaddr
#define ipv6mr_interface ipv6mr_ifindex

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
#define INET6_ADDRSTRLEN 46

#define IN6ADDR_ANY_INIT      {{{0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0}}}
#define IN6ADDR_LOOPBACK_INIT {{{0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,1}}}

extern const struct in6_addr in6addr_any;
extern const struct in6_addr in6addr_loopback;

#define IN6_IS_ADDR_UNSPECIFIED(a) \
	(!((a)->s6_addr32[0]|(a)->s6_addr32[1]|(a)->s6_addr32[2]|(a)->s6_addr32[3]))
#define IN6_IS_ADDR_LOOPBACK(a) \
	(!((a)->s6_addr32[0]|(a)->s6_addr32[1]|(a)->s6_addr32[2])&& \
	(a)->s6_addr[12]==0&&(a)->s6_addr[13]==0&& \
	(a)->s6_addr[14]==0&&(a)->s6_addr[15]==1)
#define IN6_IS_ADDR_MULTICAST(a) ((a)->s6_addr[0]==0xff)
#define IN6_IS_ADDR_LINKLOCAL(a) \
	((a)->s6_addr[0]==0xfe&&((a)->s6_addr[1]&0xc0)==0x80)
#define IN6_IS_ADDR_SITELOCAL(a) \
	((a)->s6_addr[0]==0xfe&&((a)->s6_addr[1]&0xc0)==0xc0)
#define IN6_IS_ADDR_V4MAPPED(a) \
	(!((a)->s6_addr32[0]|(a)->s6_addr32[1])&& \
	(a)->s6_addr[8]==0&&(a)->s6_addr[9]==0&& \
	(a)->s6_addr[10]==0xff&&(a)->s6_addr[11]==0xff)
#define IN6_IS_ADDR_V4COMPAT(a) \
	(!((a)->s6_addr32[0]|(a)->s6_addr32[1]|(a)->s6_addr32[2])&& \
	((a)->s6_addr[12]||(a)->s6_addr[13]||(a)->s6_addr[14]>0|| \
	(a)->s6_addr[15]>1))
#define IN6_IS_ADDR_MC_NODELOCAL(a) \
	(IN6_IS_ADDR_MULTICAST(a)&&((a)->s6_addr[1]&0x0f)==0x01)
#define IN6_IS_ADDR_MC_LINKLOCAL(a) \
	(IN6_IS_ADDR_MULTICAST(a)&&((a)->s6_addr[1]&0x0f)==0x02)
#define IN6_IS_ADDR_MC_SITELOCAL(a) \
	(IN6_IS_ADDR_MULTICAST(a)&&((a)->s6_addr[1]&0x0f)==0x05)
#define IN6_IS_ADDR_MC_ORGLOCAL(a) \
	(IN6_IS_ADDR_MULTICAST(a)&&((a)->s6_addr[1]&0x0f)==0x08)
#define IN6_IS_ADDR_MC_GLOBAL(a) \
	(IN6_IS_ADDR_MULTICAST(a)&&((a)->s6_addr[1]&0x0f)==0x0e)

#define INADDR_ANY       ((in_addr_t)0x00000000)
#define INADDR_BROADCAST ((in_addr_t)0xffffffff)
#define INADDR_NONE      ((in_addr_t)0xffffffff)
#define INADDR_LOOPBACK  ((in_addr_t)0x7f000001)

#define IN_CLASSA(a) ((((uint32_t)(a))&0x80000000U)==0)
#define IN_CLASSB(a) ((((uint32_t)(a))&0xc0000000U)==0x80000000U)
#define IN_CLASSC(a) ((((uint32_t)(a))&0xe0000000U)==0xc0000000U)
#define IN_MULTICAST(a) ((((uint32_t)(a))&0xf0000000U)==0xe0000000U)

#define IPPROTO_IP   0
#define IPPROTO_HOPOPTS 0
#define IPPROTO_ICMP 1
#define IPPROTO_IGMP 2
#define IPPROTO_IPIP 4
#define IPPROTO_TCP  6
#define IPPROTO_UDP  17
#define IPPROTO_IPV6 41
#define IPPROTO_ROUTING 43
#define IPPROTO_FRAGMENT 44
#define IPPROTO_ESP 50
#define IPPROTO_AH 51
#define IPPROTO_ICMPV6 58
#define IPPROTO_NONE 59
#define IPPROTO_DSTOPTS 60
#define IPPROTO_MH 135
#define IPPROTO_RAW  255

#define SOL_IP 0
#define SOL_IPV6 41
#define IP_TOS 1
#define IP_TTL 2
#define IP_HDRINCL 3
#define IP_PKTINFO 8
#define IP_MTU_DISCOVER 10
#define IP_RECVTTL 12
#define IP_RECVTOS 13
#define IP_MTU 14
#define IP_MULTICAST_IF 32
#define IP_MULTICAST_TTL 33
#define IP_MULTICAST_LOOP 34
#define IP_ADD_MEMBERSHIP 35
#define IP_DROP_MEMBERSHIP 36
#define IP_UNICAST_IF 50

#define IP_PMTUDISC_DONT      0
#define IP_PMTUDISC_WANT      1
#define IP_PMTUDISC_DO        2
#define IP_PMTUDISC_PROBE     3
#define IP_PMTUDISC_INTERFACE 4
#define IP_PMTUDISC_OMIT      5

#define IPV6_CHECKSUM       7
#define IPV6_2292PKTINFO     2
#define IPV6_2292HOPLIMIT    8
#define IPV6_UNICAST_HOPS  16
#define IPV6_MULTICAST_IF   17
#define IPV6_MULTICAST_HOPS 18
#define IPV6_MULTICAST_LOOP 19
#define IPV6_ADD_MEMBERSHIP 20
#define IPV6_DROP_MEMBERSHIP 21
#define IPV6_JOIN_GROUP IPV6_ADD_MEMBERSHIP
#define IPV6_LEAVE_GROUP IPV6_DROP_MEMBERSHIP
#define IPV6_MTU_DISCOVER  23
#define IPV6_MTU           24
#define IPV6_RECVERR       25
#define IPV6_V6ONLY        26
#define IPV6_RECVPKTINFO   49
#define IPV6_PKTINFO       50
#define IPV6_RECVHOPLIMIT  51
#define IPV6_HOPLIMIT      52
#define IPV6_TCLASS        67

struct in_pktinfo{
	int ipi_ifindex;
	struct in_addr ipi_spec_dst;
	struct in_addr ipi_addr;
};

struct in6_pktinfo{
	struct in6_addr ipi6_addr;
	unsigned int ipi6_ifindex;
};

#endif
