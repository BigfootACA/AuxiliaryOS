/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#ifndef ATH12K_HAL_SRNG_H
#define ATH12K_HAL_SRNG_H
#include<kernel/soc/dma.h>

struct ath12k_pci;

struct ath12k_dma_buf{
	void*cpu;
	dma_addr_t dma;
	size_t size;
};

struct ath12k_ring_layout{
	uint32_t config,doorbell,max_words;
	unsigned id,words;
	bool destination,firmware,idle;
};

struct ath12k_ring{
	struct ath12k_pci*ar;
	struct ath12k_ring_layout layout;
	struct ath12k_dma_buf desc,remote,local;
	uint32_t count,total,position,reaped;
	uint64_t polls,empty,advanced,reaps,incomplete,errors;
	bool published,ready;
};

extern int ath12k_dma_alloc(device*dev,struct ath12k_dma_buf*buf,size_t size);
extern int ath12k_dma_free(device*dev,struct ath12k_dma_buf*buf);
extern int ath12k_ring_alloc(struct ath12k_pci*ar,struct ath12k_ring*ring,
	const struct ath12k_ring_layout*layout,unsigned count);
extern int ath12k_ring_program(struct ath12k_ring*ring,uint64_t msi,unsigned message);
/* Prepare before publishing the shared pointer addresses through HTT. */
extern int ath12k_ring_program_shared(struct ath12k_ring*ring);
extern int ath12k_ring_free(struct ath12k_ring*ring,bool dma_stopped);
/* The caller serializes access and fills/consumes get() before advance(). */
extern int ath12k_ring_get(struct ath12k_ring*ring,void**desc,unsigned*index);
extern int ath12k_ring_advance(struct ath12k_ring*ring);
extern int ath12k_ring_reap(struct ath12k_ring*ring,unsigned*index);
extern int ath12k_ring_snapshot(struct ath12k_ring*ring,uint32_t*remote);
#endif
