/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#ifndef ATH10K_CE_H
#define ATH10K_CE_H
#include<kernel/soc/dma.h>

#define ATH10K_CE_COUNT 12U
struct ath10k_ce_desc{
	uint64_t address;
	uint16_t length,flags;
	uint32_t hash;
}__attribute__((packed));

struct ath10k_ce_slot{void*data;dma_addr_t dma;};
struct ath10k_ce_ring{
	struct ath10k_ce_desc*desc;
	dma_addr_t dma;
	struct ath10k_ce_slot*slots;
	unsigned count,size,read,write;
};

struct ath10k_ce_pipe{
	struct ath10k_ce_ring tx,rx;
};

struct ath10k_ce{
	device*dev;
	void*priv;
	int(*read)(void*priv,uint32_t off,uint32_t*value);
	int(*write)(void*priv,uint32_t off,uint32_t value);
	void(*receive)(void*priv,unsigned pipe,const void*data,size_t len);
	void(*transmitted)(void*priv,unsigned pipe,uint16_t id);
	struct ath10k_ce_pipe pipe[ATH10K_CE_COUNT];
	spinlock lock;
	bool published,started;
};

extern int ath10k_ce_alloc(struct ath10k_ce*ce);
extern int ath10k_ce_start(struct ath10k_ce*ce);
extern int ath10k_ce_poll(struct ath10k_ce*ce);
extern int ath10k_ce_send(struct ath10k_ce*ce,unsigned pipe,const void*data,size_t len,unsigned id);
extern int ath10k_ce_interrupts(struct ath10k_ce*ce,bool enable);
/* stopped must confirm WLAN_OFF or remote processor reset. */
extern int ath10k_ce_free(struct ath10k_ce*ce,bool stopped);
#endif
