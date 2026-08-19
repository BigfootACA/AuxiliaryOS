/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _NETINET_ICMP6_H
#define _NETINET_ICMP6_H
#include<stdint.h>
#include<netinet/in.h>

struct icmp6_hdr{
	uint8_t icmp6_type;
	uint8_t icmp6_code;
	uint16_t icmp6_cksum;
	union{
		uint32_t icmp6_un_data32[1];
		uint32_t un_data32[1];
		uint16_t icmp6_un_data16[2];
		uint8_t icmp6_un_data8[4];
	}icmp6_dataun;
};

static_assert(sizeof(struct icmp6_hdr)==8,"ICMPv6 header ABI size");

#define icmp6_data32    icmp6_dataun.icmp6_un_data32
#define icmp6_data16    icmp6_dataun.icmp6_un_data16
#define icmp6_data8     icmp6_dataun.icmp6_un_data8
#define icmp6_id        icmp6_data16[0]
#define icmp6_seq       icmp6_data16[1]
#define icmp6_pptr      icmp6_data32[0]
#define icmp6_mtu       icmp6_dataun.un_data32[0]

#define ICMP6_DST_UNREACH 1
#define ICMP6_DST_UNREACH_NOROUTE 0
#define ICMP6_DST_UNREACH_ADMIN 1
#define ICMP6_DST_UNREACH_BEYONDSCOPE 2
#define ICMP6_DST_UNREACH_ADDR 3
#define ICMP6_DST_UNREACH_NOPORT 4
#define ICMP6_DST_UNREACH_POLICY 5
#define ICMP6_DST_UNREACH_REJECT 6
#define ICMP6_PACKET_TOO_BIG 2
#define ICMP6_TIME_EXCEEDED 3
#define ICMP6_TIME_EXCEED_TRANSIT 0
#define ICMP6_TIME_EXCEED_REASSEMBLY 1
#define ICMP6_PARAM_PROB 4
#define ICMP6_PARAMPROB_HEADER 0
#define ICMP6_PARAMPROB_NEXTHEADER 1
#define ICMP6_PARAMPROB_OPTION 2
#define ICMP6_ECHO_REQUEST 128
#define ICMP6_ECHO_REPLY 129
#define MLD_LISTENER_QUERY 130
#define MLD_LISTENER_REPORT 131
#define MLD_LISTENER_REDUCTION 132
#define MLD2_LISTENER_REPORT 143
#define ND_ROUTER_SOLICIT 133
#define ND_ROUTER_ADVERT 134
#define ND_NEIGHBOR_SOLICIT 135
#define ND_NEIGHBOR_ADVERT 136
#define ND_REDIRECT 137

#define ND_OPT_SOURCE_LINKADDR 1
#define ND_OPT_TARGET_LINKADDR 2
#define ND_OPT_PREFIX_INFORMATION 3
#define ND_OPT_REDIRECTED_HEADER 4
#define ND_OPT_MTU 5
#define ND_OPT_RDNSS 25

#define ND_OPT_PI_FLAG_ONLINK 0x80U
#define ND_OPT_PI_FLAG_AUTO   0x40U
#define ND_RA_FLAG_MANAGED    0x80U
#define ND_RA_FLAG_OTHER      0x40U
#define ND_RA_FLAG_HOME_AGENT 0x20U
#define ND_RA_FLAG_RTPREF_MASK 0x18U

struct nd_router_solicit{
	struct icmp6_hdr nd_rs_hdr;
};

struct nd_router_advert{
	struct icmp6_hdr nd_ra_hdr;
	uint32_t nd_ra_reachable;
	uint32_t nd_ra_retransmit;
};

#define nd_rs_type     nd_rs_hdr.icmp6_type
#define nd_rs_code     nd_rs_hdr.icmp6_code
#define nd_rs_cksum    nd_rs_hdr.icmp6_cksum
#define nd_rs_reserved nd_rs_hdr.icmp6_data32[0]
#define nd_ra_type     nd_ra_hdr.icmp6_type
#define nd_ra_code     nd_ra_hdr.icmp6_code
#define nd_ra_cksum    nd_ra_hdr.icmp6_cksum
#define nd_ra_curhoplimit nd_ra_hdr.icmp6_data8[0]
#define nd_ra_flags_reserved nd_ra_hdr.icmp6_data8[1]
#define nd_ra_router_lifetime nd_ra_hdr.icmp6_data16[1]

struct nd_opt_prefix_info{
	uint8_t nd_opt_pi_type;
	uint8_t nd_opt_pi_len;
	uint8_t nd_opt_pi_prefix_len;
	uint8_t nd_opt_pi_flags_reserved;
	uint32_t nd_opt_pi_valid_time;
	uint32_t nd_opt_pi_preferred_time;
	uint32_t nd_opt_pi_reserved2;
	struct in6_addr nd_opt_pi_prefix;
}__attribute__((packed));

struct nd_opt_mtu{
	uint8_t nd_opt_mtu_type;
	uint8_t nd_opt_mtu_len;
	uint16_t nd_opt_mtu_reserved;
	uint32_t nd_opt_mtu_mtu;
}__attribute__((packed));

struct nd_opt_rdnss{
	uint8_t nd_opt_rdnss_type;
	uint8_t nd_opt_rdnss_len;
	uint16_t nd_opt_rdnss_reserved;
	uint32_t nd_opt_rdnss_lifetime;
	struct in6_addr nd_opt_rdnss_addr[];
}__attribute__((packed));

static_assert(sizeof(struct nd_router_advert)==16,"router advertisement size");
static_assert(sizeof(struct nd_opt_prefix_info)==32,"prefix option size");
static_assert(sizeof(struct nd_opt_mtu)==8,"MTU option size");
static_assert(sizeof(struct nd_opt_rdnss)==8,"RDNSS option header size");

struct nd_neighbor_solicit{
	struct icmp6_hdr nd_ns_hdr;
	struct in6_addr nd_ns_target;
};

struct nd_neighbor_advert{
	struct icmp6_hdr nd_na_hdr;
	struct in6_addr nd_na_target;
};

#define nd_ns_type     nd_ns_hdr.icmp6_type
#define nd_ns_code     nd_ns_hdr.icmp6_code
#define nd_ns_cksum    nd_ns_hdr.icmp6_cksum
#define nd_ns_reserved nd_ns_hdr.icmp6_data32[0]
#define nd_na_type     nd_na_hdr.icmp6_type
#define nd_na_code     nd_na_hdr.icmp6_code
#define nd_na_cksum    nd_na_hdr.icmp6_cksum
#define nd_na_flags_reserved nd_na_hdr.icmp6_data32[0]

#define ND_NA_FLAG_ROUTER    0x80000000U
#define ND_NA_FLAG_SOLICITED 0x40000000U
#define ND_NA_FLAG_OVERRIDE  0x20000000U

#define ICMP6_FILTER 1
#ifndef __ICMP6_FILTER_DEFINED
#define __ICMP6_FILTER_DEFINED
struct icmp6_filter{
	union{
		uint32_t icmp6_filt[8];
		uint32_t data[8];
	};
};
#endif

#define ICMP6_FILTER_WILLPASS(type,filter) \
	(!((filter)->icmp6_filt[(type)>>5]&(1U<<((type)&31))))
#define ICMP6_FILTER_WILLBLOCK(type,filter) \
	(!ICMP6_FILTER_WILLPASS((type),(filter)))
#define ICMP6_FILTER_SETPASS(type,filter) \
	((filter)->icmp6_filt[(type)>>5]&=~(1U<<((type)&31)))
#define ICMP6_FILTER_SETBLOCK(type,filter) \
	((filter)->icmp6_filt[(type)>>5]|=(1U<<((type)&31)))
#define ICMP6_FILTER_SETPASSALL(filter) \
	__builtin_memset((filter),0,sizeof(*(filter)))
#define ICMP6_FILTER_SETBLOCKALL(filter) \
	__builtin_memset((filter),0xff,sizeof(*(filter)))

struct nd_opt_hdr{
	uint8_t nd_opt_type;
	uint8_t nd_opt_len;
};

#endif
