/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _LINUX_IF_PACKET_H
#define _LINUX_IF_PACKET_H
#include<stdint.h>
#include<sys/socket.h>

struct sockaddr_pkt{
	unsigned short spkt_family;
	unsigned char spkt_device[14];
	uint16_t spkt_protocol;
};

struct sockaddr_ll{
	unsigned short sll_family;
	uint16_t sll_protocol;
	int sll_ifindex;
	unsigned short sll_hatype;
	unsigned char sll_pkttype;
	unsigned char sll_halen;
	unsigned char sll_addr[8];
};

#define PACKET_HOST      0
#define PACKET_BROADCAST 1
#define PACKET_MULTICAST 2
#define PACKET_OTHERHOST 3
#define PACKET_OUTGOING  4
#define PACKET_LOOPBACK  5
#define PACKET_USER      6
#define PACKET_KERNEL    7
#define PACKET_FASTROUTE 6

#define PACKET_ADD_MEMBERSHIP   1
#define PACKET_DROP_MEMBERSHIP  2
#define PACKET_RECV_OUTPUT      3
#define PACKET_RX_RING          5
#define PACKET_STATISTICS       6
#define PACKET_COPY_THRESH      7
#define PACKET_AUXDATA          8
#define PACKET_ORIGDEV          9
#define PACKET_VERSION          10
#define PACKET_HDRLEN           11
#define PACKET_RESERVE          12
#define PACKET_TX_RING          13
#define PACKET_LOSS             14
#define PACKET_VNET_HDR         15
#define PACKET_TX_TIMESTAMP     16
#define PACKET_TIMESTAMP        17
#define PACKET_FANOUT           18
#define PACKET_TX_HAS_OFF       19
#define PACKET_QDISC_BYPASS     20
#define PACKET_ROLLOVER_STATS   21
#define PACKET_FANOUT_DATA      22
#define PACKET_IGNORE_OUTGOING  23
#define PACKET_VNET_HDR_SZ      24

#define PACKET_FANOUT_HASH                  0
#define PACKET_FANOUT_LB                    1
#define PACKET_FANOUT_CPU                   2
#define PACKET_FANOUT_ROLLOVER              3
#define PACKET_FANOUT_RND                   4
#define PACKET_FANOUT_QM                    5
#define PACKET_FANOUT_CBPF                  6
#define PACKET_FANOUT_EBPF                  7
#define PACKET_FANOUT_FLAG_ROLLOVER         0x1000
#define PACKET_FANOUT_FLAG_UNIQUEID         0x2000
#define PACKET_FANOUT_FLAG_IGNORE_OUTGOING  0x4000
#define PACKET_FANOUT_FLAG_DEFRAG           0x8000

struct tpacket_stats{
	unsigned int tp_packets;
	unsigned int tp_drops;
};

struct tpacket_stats_v3{
	unsigned int tp_packets;
	unsigned int tp_drops;
	unsigned int tp_freeze_q_cnt;
};

struct tpacket_rollover_stats{
	uint64_t tp_all __attribute__((aligned(8)));
	uint64_t tp_huge __attribute__((aligned(8)));
	uint64_t tp_failed __attribute__((aligned(8)));
};

union tpacket_stats_u{
	struct tpacket_stats stats1;
	struct tpacket_stats_v3 stats3;
};

struct tpacket_auxdata{
	uint32_t tp_status;
	uint32_t tp_len;
	uint32_t tp_snaplen;
	uint16_t tp_mac;
	uint16_t tp_net;
	uint16_t tp_vlan_tci;
	uint16_t tp_vlan_tpid;
};

#define TP_STATUS_KERNEL          0
#define TP_STATUS_USER            (1U<<0)
#define TP_STATUS_COPY            (1U<<1)
#define TP_STATUS_LOSING          (1U<<2)
#define TP_STATUS_CSUMNOTREADY     (1U<<3)
#define TP_STATUS_VLAN_VALID       (1U<<4)
#define TP_STATUS_BLK_TMO          (1U<<5)
#define TP_STATUS_VLAN_TPID_VALID  (1U<<6)
#define TP_STATUS_CSUM_VALID       (1U<<7)
#define TP_STATUS_GSO_TCP          (1U<<8)
#define TP_STATUS_AVAILABLE        0
#define TP_STATUS_SEND_REQUEST     (1U<<0)
#define TP_STATUS_SENDING          (1U<<1)
#define TP_STATUS_WRONG_FORMAT     (1U<<2)
#define TP_STATUS_TS_SOFTWARE      (1U<<29)
#define TP_STATUS_TS_SYS_HARDWARE  (1U<<30)
#define TP_STATUS_TS_RAW_HARDWARE  (1U<<31)

#define TP_FT_REQ_FILL_RXHASH 0x1

struct tpacket_hdr{
	unsigned long tp_status;
	unsigned int tp_len;
	unsigned int tp_snaplen;
	unsigned short tp_mac;
	unsigned short tp_net;
	unsigned int tp_sec;
	unsigned int tp_usec;
};

struct tpacket2_hdr{
	uint32_t tp_status;
	uint32_t tp_len;
	uint32_t tp_snaplen;
	uint16_t tp_mac;
	uint16_t tp_net;
	uint32_t tp_sec;
	uint32_t tp_nsec;
	uint16_t tp_vlan_tci;
	uint16_t tp_vlan_tpid;
	uint8_t tp_padding[4];
};

struct tpacket_hdr_variant1{
	uint32_t tp_rxhash;
	uint32_t tp_vlan_tci;
	uint16_t tp_vlan_tpid;
	uint16_t tp_padding;
};

struct tpacket3_hdr{
	uint32_t tp_next_offset;
	uint32_t tp_sec;
	uint32_t tp_nsec;
	uint32_t tp_snaplen;
	uint32_t tp_len;
	uint32_t tp_status;
	uint16_t tp_mac;
	uint16_t tp_net;
	union{struct tpacket_hdr_variant1 hv1;};
	uint8_t tp_padding[8];
};

struct tpacket_bd_ts{
	unsigned int ts_sec;
	union{
		unsigned int ts_usec;
		unsigned int ts_nsec;
	};
};

struct tpacket_hdr_v1{
	uint32_t block_status;
	uint32_t num_pkts;
	uint32_t offset_to_first_pkt;
	uint32_t blk_len;
	uint64_t seq_num __attribute__((aligned(8)));
	struct tpacket_bd_ts ts_first_pkt;
	struct tpacket_bd_ts ts_last_pkt;
};

union tpacket_bd_header_u{
	struct tpacket_hdr_v1 bh1;
};

struct tpacket_block_desc{
	uint32_t version;
	uint32_t offset_to_priv;
	union tpacket_bd_header_u hdr;
};

#define TPACKET_ALIGNMENT 16
#define TPACKET_ALIGN(value) (((value)+TPACKET_ALIGNMENT-1)&~(TPACKET_ALIGNMENT-1))
#define TPACKET_HDRLEN \
	(TPACKET_ALIGN(sizeof(struct tpacket_hdr))+sizeof(struct sockaddr_ll))
#define TPACKET2_HDRLEN \
	(TPACKET_ALIGN(sizeof(struct tpacket2_hdr))+sizeof(struct sockaddr_ll))
#define TPACKET3_HDRLEN \
	(TPACKET_ALIGN(sizeof(struct tpacket3_hdr))+sizeof(struct sockaddr_ll))

enum tpacket_versions{TPACKET_V1,TPACKET_V2,TPACKET_V3};

struct tpacket_req{
	unsigned int tp_block_size;
	unsigned int tp_block_nr;
	unsigned int tp_frame_size;
	unsigned int tp_frame_nr;
};

struct tpacket_req3{
	unsigned int tp_block_size;
	unsigned int tp_block_nr;
	unsigned int tp_frame_size;
	unsigned int tp_frame_nr;
	unsigned int tp_retire_blk_tov;
	unsigned int tp_sizeof_priv;
	unsigned int tp_feature_req_word;
};

union tpacket_req_u{
	struct tpacket_req req;
	struct tpacket_req3 req3;
};

struct packet_mreq{
	int mr_ifindex;
	unsigned short mr_type;
	unsigned short mr_alen;
	unsigned char mr_address[8];
};

#define PACKET_MR_MULTICAST 0
#define PACKET_MR_PROMISC   1
#define PACKET_MR_ALLMULTI  2
#define PACKET_MR_UNICAST   3

struct fanout_args{
#if __BYTE_ORDER__==__ORDER_LITTLE_ENDIAN__
	uint16_t id;
	uint16_t type_flags;
#else
	uint16_t type_flags;
	uint16_t id;
#endif
	uint32_t max_num_members;
};

#endif
