/* SPDX-License-Identifier: BSD-3-Clause-Clear */
/* Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries. */
#include<defines.h>
#include"rx.h"

struct packet_header64{uint64_t tag,ppdu;uint8_t data[112];};
struct packet_header32{uint32_t tag;uint64_t ppdu;uint8_t data[112];};
struct rx64{
	uint64_t end_tag;
	uint8_t end[128],padding[8];
	uint64_t mpdu_tag;
	uint8_t mpdu[120];
	struct packet_header64 packet;
};
struct rx32{
	uint32_t end_tag;
	uint8_t end[128],padding[8];
	uint32_t mpdu_tag;
	uint8_t mpdu[120];
	struct packet_header32 packet;
};

static_assert(sizeof(struct rx64)==400);
static_assert(sizeof(struct rx32)==392);

const struct ath12k_rx_layout ath12k_rx_wcn7850={
	.size=sizeof(struct rx64),.tag_bytes=8,.msdu=offsetof(struct rx64,end),
	.mpdu=offsetof(struct rx64,mpdu),.header=offsetof(struct rx64,packet),
	.pn=12,.info2=28,.info4=44,.info5=48,.queue=4,.queue_hi=8,.peer_meta=32,
};

const struct ath12k_rx_layout ath12k_rx_wcn7860={
	.size=sizeof(struct rx32),.tag_bytes=4,.msdu=offsetof(struct rx32,end),
	.mpdu=offsetof(struct rx32,mpdu),.header=offsetof(struct rx32,packet),
	.pn=16,.info2=4,.info4=32,.info5=48,.queue=8,.queue_hi=12,.peer_meta=36,
};
