/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#ifndef ATH12K_TX_H
#define ATH12K_TX_H
#include"packet.h"

#define ATH12K_TX_PREFIX 128U
#define ATH12K_TX_REASONS 16U

enum ath12k_tx_source{ATH12K_TX_TQM=0,ATH12K_TX_FIRMWARE=3};

enum ath12k_tx_encap{ATH12K_TX_RAW,ATH12K_TX_NATIVE,ATH12K_TX_ETHERNET};

struct ath12k_tx_request{
	unsigned bank,vdev,pdev,lmac,ast,hash,tid,cipher,encap;
	bool lookup_override;
};

struct ath12k_tx_result{
	dma_addr_t dma;
	unsigned cookie,module,reason;
};

extern int ath12k_tx_descriptor(struct ath12k_packet*packet,unsigned capacity,
	const struct ath12k_tx_request*request,unsigned rbm,const void*data,size_t length,
	void*descriptor,size_t descriptor_capacity);
extern int ath12k_tx_completion(const void*data,size_t length,struct ath12k_tx_result*result);
extern const char*ath12k_tx_status_name(unsigned module,unsigned reason);
#endif
