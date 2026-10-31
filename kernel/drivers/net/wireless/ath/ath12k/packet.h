/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#ifndef ATH12K_PACKET_H
#define ATH12K_PACKET_H
#include"hal-srng.h"

struct ath12k_packet{
	void*cpu;
	dma_addr_t dma;
	unsigned cookie,state;
};

struct ath12k_packets{
	struct ath12k_pci*ar;
	struct ath12k_dma_buf*banks;
	struct ath12k_packet*packet;
	unsigned count,bytes,stride,index_bits,next,num_banks,bank_entries;
	bool ready,published,retiring;
};

/* Callers serialize pool operations and retain published DMA until reset. */
extern int ath12k_packets_alloc(struct ath12k_pci*ar,unsigned count,unsigned bytes,
	struct ath12k_packets**owner);
extern int ath12k_packets_free(struct ath12k_packets**owner,bool dma_stopped);
extern int ath12k_packet_reserve(struct ath12k_packets*pool,struct ath12k_packet**packet);
extern int ath12k_packet_cancel(struct ath12k_packets*pool,unsigned cookie);
/* Publish ownership before advancing the descriptor ring. */
extern int ath12k_packet_publish(struct ath12k_packets*pool,unsigned cookie);
/* Undo publication when the descriptor ring cannot be advanced. */
extern int ath12k_packet_unpublish(struct ath12k_packets*pool,unsigned cookie);
extern int ath12k_packet_lookup(struct ath12k_packets*pool,unsigned cookie,dma_addr_t address,
	struct ath12k_packet**packet);
extern int ath12k_packet_complete(struct ath12k_packets*pool,unsigned cookie,dma_addr_t address);
#endif
