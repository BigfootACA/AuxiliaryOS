/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#ifndef ATH10K_NATIVE_HTT_H
#define ATH10K_NATIVE_HTT_H
#include<kernel/net/mac80211.h>
#include"wmi.h"

#define ATH10K_HTT_RX_COUNT 512U
#define ATH10K_HTT_TX_COUNT 1056U
#define ATH10K_HTT_BUFFER 2048U
enum ath10k_htt_state{
	ATH10K_HTT_VERSION,ATH10K_HTT_WAIT_VERSION,ATH10K_HTT_BANK,
	ATH10K_HTT_RING,ATH10K_HTT_AGGREGATION,ATH10K_HTT_RUNNING,
};
enum ath10k_peer_state{ATH10K_PEER_NONE,ATH10K_PEER_CREATING,ATH10K_PEER_MAPPED,ATH10K_PEER_DELETING};

struct ath10k_rx_descriptor{
	uint32_t base,attention,frag[2],mpdu_start[3],msdu_start[5],msdu_end[14],mpdu_end;
	uint32_t ppdu_start[10],ppdu_end[37];
	uint8_t header[64];
}__attribute__((packed));

struct ath10k_htt_buffer{
	void*data;
	dma_addr_t dma;
	bool busy,mgmt;
	uint64_t deadline;
};
struct ath10k_htt{
	struct ath10k_wmi*wmi;
	struct ieee80211_hw*hw;
	struct ath10k_htt_buffer rx[ATH10K_HTT_RX_COUNT],tx[ATH10K_HTT_TX_COUNT];
	uint64_t*ring;
	dma_addr_t ring_dma,index_dma,fragments_dma;
	uint32_t*index;
	uint8_t*fragments;
	unsigned posted,write;
	enum ath10k_htt_state state;
	uint32_t frequency;
	uint8_t peer_address[6];
	uint16_t peer_id;
	enum ath10k_peer_state peer_state;
	spinlock lock;
	bool allocated,published;
	uint64_t deadline,received,transmitted;
	int error;
};

/* The device I/O mutex serializes poll, RX, TX and lifecycle operations. */
extern int ath10k_htt_alloc(struct ath10k_htt*h,struct ath10k_wmi*w,uint64_t now);
extern int ath10k_htt_free(struct ath10k_htt*h,bool stopped);
extern int ath10k_htt_poll(struct ath10k_htt*h,uint64_t now);
extern void ath10k_htt_receive(struct ath10k_htt*h,const void*data,size_t len);
extern void ath10k_htt_management_complete(struct ath10k_htt*h,unsigned id);
extern int ath10k_htt_transmit(struct ath10k_htt*h,struct sk_buff*skb);
#endif
