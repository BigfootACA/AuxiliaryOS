/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#ifndef ATH12K_RX_H
#define ATH12K_RX_H
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>

#define ATH12K_RX_MSDU_ERRORS 0xfc439000U

struct ath12k_rx_layout{
	unsigned size,tag_bytes,msdu,mpdu,header,pn,info2,info4,info5,queue,queue_hi,peer_meta;
};

struct ath12k_rx_info{
	const uint8_t*data;
	unsigned length,format,cipher,tid,key,frequency,rssi;
	uint64_t pn;
	uint64_t queue;
	unsigned peer,vdev,queue_number,peer_meta,pad,key_octet,frame_control;
	uint8_t transmitter[6];
	bool multicast;
	bool encrypted,decrypted,first,last;
	/* A TKIP group frame whose Michael MIC did not match. */
	bool mic_error;
};

struct ath12k_rx_observation{
	uint32_t flags,end;
	unsigned protocol,ip_proto,format,length,tid,fc;
	bool first,last,multicast,ip_csum_fail,l4_csum_fail,hw_ipv4;
};

extern const struct ath12k_rx_layout ath12k_rx_wcn7850,ath12k_rx_wcn7860;
extern int ath12k_rx_decode(const struct ath12k_rx_layout*layout,
	const void*data,size_t capacity,struct ath12k_rx_info*info);
extern int ath12k_rx_mpdu(const struct ath12k_rx_info*info,void*data,size_t capacity,size_t*length);
struct ieee80211_rx_status;
extern void ath12k_rx_status(const struct ath12k_rx_info*info,struct ieee80211_rx_status*status);
extern int ath12k_rx_observe(const struct ath12k_rx_layout*layout,
	const void*data,size_t capacity,struct ath12k_rx_observation*observation);
#endif
