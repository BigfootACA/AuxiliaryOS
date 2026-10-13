/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_SOC_DMA_SUN4I_DMA_SUN4I_DMA_H
#define KERNEL_DRIVERS_SOC_DMA_SUN4I_DMA_SUN4I_DMA_H

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/log.h>
#include<kernel/core/irq.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/dma.h>
#include<kernel/soc/reset.h>
#include<kernel/soc/clock.h>
#include<platform.h>

#define SUN4I_IRQ_ENABLE                0x000U
#define SUN4I_IRQ_STATUS                0x004U
#define SUN4I_NDMA_BASE(n)              (0x100U+(n)*0x20U)
#define SUN4I_DDMA_BASE(n)              (0x300U+(n)*0x20U)
#define SUN4I_CHAN_CFG                  0x00U
#define SUN4I_CHAN_SRC                  0x04U
#define SUN4I_CHAN_DST                  0x08U
#define SUN4I_CHAN_COUNT                0x0cU
#define SUN4I_DDMA_PARA                 0x18U

#define SUN4I_CFG_LOADING               BIT(31)
#define SUN4I_CFG_DST_WIDTH(v)          ((uint32_t)(v)<<25)
#define SUN4I_CFG_DST_BURST(v)          ((uint32_t)(v)<<23)
#define SUN4I_CFG_DST_MODE(v)           ((uint32_t)(v)<<21)
#define SUN4I_CFG_DST_DRQ(v)            ((uint32_t)(v)<<16)
#define SUN4I_CFG_SRC_WIDTH(v)          ((uint32_t)(v)<<9)
#define SUN4I_CFG_SRC_BURST(v)          ((uint32_t)(v)<<7)
#define SUN4I_CFG_SRC_MODE(v)           ((uint32_t)(v)<<5)
#define SUN4I_CFG_SRC_DRQ(v)            ((uint32_t)(v))
#define SUNIV_CFG_DST_WIDTH(v)          ((uint32_t)(v)<<24)
#define SUNIV_CFG_SRC_WIDTH(v)          ((uint32_t)(v)<<8)
#define SUN4I_CFG_REMAIN_COUNT          BIT(15)

#define SUN4I_MODE_LINEAR               0U
#define SUN4I_MODE_IO                   1U
#define SUN4I_NDMA_MAX_BYTES            (128U*1024U)
#define SUN4I_DDMA_MAX_BYTES            (16U*1024U*1024U)
#define SUN4I_MAX_PCHANS                16U
#define SUN4I_MAX_VCHANS                96U
#define SUN4I_MAX_SEGMENTS              65536U
#define SUN4I_STATUS_HISTORY            16U

#define SUN4I_DDMA_PARA_DST_BLOCK(n)    (((n)-1U)<<24)
#define SUN4I_DDMA_PARA_DST_WAIT(n)     (((n)-1U)<<16)
#define SUN4I_DDMA_PARA_SRC_BLOCK(n)    (((n)-1U)<<8)
#define SUN4I_DDMA_PARA_SRC_WAIT(n)     (((n)-1U)<<0)
#define SUN4I_DDMA_MAGIC_PARA           (SUN4I_DDMA_PARA_DST_BLOCK(1)|\
	SUN4I_DDMA_PARA_DST_WAIT(2)|SUN4I_DDMA_PARA_SRC_BLOCK(1)|\
	SUN4I_DDMA_PARA_SRC_WAIT(2))

typedef struct sun4i_dma sun4i_dma;
typedef struct sun4i_dma_chan sun4i_dma_chan;
typedef struct sun4i_dma_desc sun4i_dma_desc;

typedef struct sun4i_dma_config{
	unsigned ndma_channels;
	unsigned ndma_vchans;
	unsigned ddma_channels;
	unsigned ddma_vchans;
	unsigned ndma_limit;
	unsigned ddma_limit;
	unsigned ndma_sdram;
	unsigned ddma_sdram;
	unsigned max_burst;
	bool suniv_widths;
	bool has_reset;
}sun4i_dma_config;

typedef struct sun4i_dma_segment{
	dma_addr_t src;
	dma_addr_t dst;
	size_t length;
	uint32_t cfg;
	uint32_t para;
	bool period_end;
}sun4i_dma_segment;

typedef struct sun4i_dma_history{
	dma_cookie_t cookie;
	dma_status status;
	size_t residue;
	size_t transferred;
}sun4i_dma_history;

struct sun4i_dma_desc{
	dma_async_tx_descriptor tx;
	sun4i_dma_desc*next;
	size_t total;
	size_t period;
	unsigned count;
	unsigned index;
	unsigned flags;
	bool cyclic;
	sun4i_dma_segment segments[];
};

typedef struct sun4i_dma_pchan{
	sun4i_dma_chan*owner;
	unsigned offset;
	bool dedicated;
}sun4i_dma_pchan;

struct sun4i_dma_chan{
	sun4i_dma*controller;
	dma_chan*chan;
	dma_slave_config config;
	sun4i_dma_desc*pending_head;
	sun4i_dma_desc*pending_tail;
	sun4i_dma_desc*active;
	sun4i_dma_chan*ready_next;
	sun4i_dma_history history[SUN4I_STATUS_HISTORY];
	dma_addr_t resume_src;
	dma_addr_t resume_dst;
	size_t resume_length;
	uint32_t resume_cfg;
	uint32_t resume_para;
	unsigned pchan;
	unsigned endpoint;
	unsigned history_next;
	unsigned history_count;
	bool dedicated;
	bool translated;
	bool configured;
	bool paused;
	bool ready;
	bool resume_valid;
};

struct sun4i_dma{
	device*dev;
	const sun4i_dma_config*cfg;
	uint8_t*base;
	size_t size;
	clk*clock;
	reset_control*reset;
	unsigned irq;
	unsigned pchan_count;
	unsigned vchan_count;
	irq_type irq_type;
	sun4i_dma_pchan*pchans;
	sun4i_dma_chan*vchans;
	sun4i_dma_chan*ready_head;
	sun4i_dma_chan*ready_tail;
	dma_device engine;
	spinlock lock;
	bool clock_enabled;
	bool reset_deasserted;
	bool irq_registered;
	bool irq_enabled;
	bool removing;
};

typedef struct sun4i_callback{
	dma_async_callback callback;
	void*parameter;
}sun4i_callback;

static inline uint32_t sun4i_read(sun4i_dma*d,unsigned offset){
	return mmio_read32(d->base+offset);
}

static inline void sun4i_write(sun4i_dma*d,unsigned offset,uint32_t value){
	mmio_write32(d->base+offset,value);
}

static inline uint32_t sun4i_pchan_read(sun4i_dma*d,unsigned id,unsigned offset){
	return sun4i_read(d,d->pchans[id].offset+offset);
}

static inline void sun4i_pchan_write(sun4i_dma*d,unsigned id,unsigned offset,uint32_t value){
	sun4i_write(d,d->pchans[id].offset+offset,value);
}

extern sun4i_dma_chan*sun4i_channel(dma_chan*chan);
extern void sun4i_desc_append(sun4i_dma_desc**head,sun4i_dma_desc**tail,sun4i_dma_desc*desc);
extern sun4i_dma_desc*sun4i_desc_pop(sun4i_dma_desc**head,sun4i_dma_desc**tail);
extern void sun4i_free_list(sun4i_dma_desc*head,bool callbacks);

extern int sun4i_alloc_chan(dma_chan*chan);
extern int sun4i_config(dma_chan*chan,const dma_slave_config*config);
extern dma_async_tx_descriptor*sun4i_prep_memcpy(dma_chan*chan,dma_addr_t dst,dma_addr_t src,size_t length,unsigned flags);
extern dma_async_tx_descriptor*sun4i_prep_slave_sg(dma_chan*chan,const dma_sg*sg,unsigned sg_count,dma_transfer_direction direction,unsigned flags);
extern dma_async_tx_descriptor*sun4i_prep_cyclic(dma_chan*chan,dma_addr_t buffer,size_t length,size_t period,dma_transfer_direction direction,unsigned flags);
extern int sun4i_free_descriptor(dma_async_tx_descriptor*tx);

extern void sun4i_ready_add_locked(sun4i_dma*d,sun4i_dma_chan*state);
extern void sun4i_program_locked(sun4i_dma*d,sun4i_dma_chan*state);
extern void sun4i_release_pchan_locked(sun4i_dma*d,unsigned id);
extern void sun4i_schedule_locked(sun4i_dma*d);
extern void sun4i_record_locked(sun4i_dma_chan*state,sun4i_dma_desc*desc,dma_status status,size_t residue);

extern bool sun4i_irq_handler(unsigned irq,void*arg);
extern dma_chan*sun4i_xlate(dma_device*engine,const uint32_t*args,unsigned count);
extern void sun4i_mask_hardware(sun4i_dma*d);
extern const dma_device_ops sun4i_dma_ops;

#endif
