/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _MHI_HOST_INTERNAL_H
#define _MHI_HOST_INTERNAL_H

#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<endian.h>
#include<platform.h>
#include<kernel/bus/mhi.h>
#include<kernel/task/sync.h>
#include<kernel/time/timer.h>

#define MHICFG 0x10
#define CHDBOFF 0x18
#define ERDBOFF 0x20
#define BHIOFF 0x28
#define BHIEOFF 0x2c
#define MHICTRL 0x38
#define MHISTATUS 0x48
#define CCABAP 0x58
#define ECABAP 0x60
#define CRCBAP 0x68
#define CRDB 0x70
#define MHICTRLBASE 0x80
#define MHICTRLLIMIT 0x88
#define MHIDATABASE 0x98
#define MHIDATALIMIT 0xa0
#define BHI_IMGADDR 0x08
#define BHI_IMGSIZE 0x10
#define BHI_IMGTXDB 0x18
#define BHI_INTVEC 0x20
#define BHI_EXECENV 0x28
#define BHI_STATUS 0x2c
#define BHIE_TXVECADDR 0x2c
#define BHIE_TXVECSIZE 0x34
#define BHIE_TXVECDB 0x3c
#define BHIE_TXVECSTATUS 0x44
#define BHIE_RXVECADDR 0x60
#define BHIE_RXVECSIZE 0x68
#define BHIE_RXVECDB 0x70
#define BHIE_RXVECSTATUS 0x78
#define MHI_DEV_WAKE_DB 127
#define MHI_CMD_START_CHAN 18
#define MHI_PKT_TYPE_STATE_CHANGE_EVENT 0x20
#define MHI_PKT_TYPE_CMD_COMPLETION_EVENT 0x21
#define MHI_PKT_TYPE_TX_EVENT 0x22
#define MHI_PKT_TYPE_EE_EVENT 0x40

typedef struct mhi_ring_element{
	uint64_t ptr;
	uint32_t dword[2];
}mhi_ring_element;

typedef struct mhi_context{
	uint32_t config,type,index;
	uint64_t rbase,rlen,rp,wp;
}__attribute__((packed,aligned(4))) mhi_context;

typedef struct mhi_buf{
	void*buf;
	dma_addr_t dma;
	size_t len;
}mhi_buf;

typedef struct mhi_ring{
	mhi_buf allocation;
	mhi_ring_element*base;
	dma_addr_t dma;
	unsigned elements,rp,wp;
}mhi_ring;

typedef struct mhi_buf_info{
	mhi_buf bounce;
	void*buf,*cookie;
	size_t len;
}mhi_buf_info;

typedef struct mhi_chan{
	mhi_channel_config config;
	mhi_ring ring;
	mhi_buf_info*buffers;
	mhi_xfer_cb callback;
	unsigned state;
	uint64_t deadline;
}mhi_chan;

typedef struct mhi_event{
	mhi_event_config config;
	mhi_ring ring;
}mhi_event;

typedef struct bhi_vec_entry{
	uint64_t dma_addr,size;
}bhi_vec_entry;

typedef enum mhi_boot_phase{
	MHI_BOOT_OFF,
	MHI_BOOT_BHI,
	MHI_BOOT_READY,
	MHI_BOOT_SBL,
	MHI_BOOT_BHIE,
	MHI_BOOT_MISSION,
	MHI_BOOT_RUNNING,
	MHI_BOOT_RDDM,
	MHI_BOOT_ERROR,
}mhi_boot_phase;

struct mhi_host{
	mutex lock;
	unsigned max_chan,num_events;
	mhi_chan*channels;
	mhi_event*events;
	mhi_buf chan_ctxt,event_ctxt,cmd_ctxt;
	mhi_ring command;
	mhi_buf sbl,vectors;
	mhi_buf*segments;
	unsigned num_segments;
	mhi_buf*rddm;
	unsigned rddm_entries;
	uint32_t rddm_sequence;
	uint32_t bhi,bhie,chdb,erdb,sequence;
	mhi_boot_phase phase;
	mhi_ee_type ee;
	mhi_state state;
	uint64_t deadline;
	/*
	 * The mission mode EE event arrived: the EE register shows AMSS before
	 * the device accepts commands, as Linux starts channels only after it.
	 */
	bool mission_event;
	int error;
	bool prepared,mmio,started,rddm_ready,rddm_done;
};

extern int mhi_read_reg(mhi_controller*c,uint32_t off,uint32_t*value);
extern int mhi_write_reg(mhi_controller*c,uint32_t off,uint32_t value);
extern int mhi_write_db(mhi_controller*c,uint32_t off,uint64_t value);
extern int mhi_alloc_buf(mhi_controller*c,mhi_buf*buf,size_t len);
extern int mhi_free_buf(mhi_controller*c,mhi_buf*buf);
extern int mhi_alloc_ring(mhi_controller*c,mhi_ring*ring,unsigned elements);
extern int mhi_free_ring(mhi_controller*c,mhi_ring*ring);
extern int mhi_ring_index(const mhi_ring*ring,uint64_t ptr,unsigned*index);
extern void mhi_set_context(mhi_context*ctx,const mhi_ring*ring);
extern int mhi_init_mmio(mhi_controller*c);
extern int mhi_fw_load_handler(mhi_controller*c);
extern int mhi_boot_step(mhi_controller*c,uint64_t now);
extern int mhi_ring_m0_doorbells(mhi_controller*c);
extern int mhi_free_firmware(mhi_controller*c);
extern int mhi_rddm_alloc(mhi_controller*c);
extern int mhi_rddm_program(mhi_controller*c);
extern void mhi_rddm_free(mhi_controller*c);
extern int mhi_rddm_sfr(mhi_host*h,char*text,size_t capacity);

static inline unsigned mhi_next(const mhi_ring*ring,unsigned index){
	return (index+1)%ring->elements;
}

static inline uint64_t mhi_ring_ptr(const mhi_ring*ring,unsigned index){
	return ring->dma+index*sizeof(mhi_ring_element);
}

static inline int mhi_fail(mhi_host*h,int error){
	h->phase=MHI_BOOT_ERROR;
	h->error=error;
	return error;
}

#endif
