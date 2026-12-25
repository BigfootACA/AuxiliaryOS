/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_SOC_DMA_SUN6I_DMA_SUN6I_DMA_H
#define KERNEL_DRIVERS_SOC_DMA_SUN6I_DMA_SUN6I_DMA_H

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<limits.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/irq.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/task/workqueue.h>
#include<kernel/soc/dma.h>
#include<kernel/soc/reset.h>
#include<kernel/soc/clock.h>
#include<platform.h>

#define SUN6I_IRQ_ENABLE(n)             ((n)*4U)
#define SUN6I_IRQ_STATUS(n)             (0x10U+(n)*4U)
#define SUN6I_IRQ_HALF                  BIT(0)
#define SUN6I_IRQ_PACKAGE               BIT(1)
#define SUN6I_IRQ_QUEUE                 BIT(2)
#define SUN6I_IRQ_CHANNELS              8U
#define SUN6I_IRQ_WIDTH                 4U
#define SUN6I_MAX_PCHANS                32U
#define SUN6I_MAX_VCHANS                256U

#define SUN6I_A23_AUTOGATE              0x20U
#define SUN6I_H3_AUTOGATE               0x28U
#define SUN6I_AUTOGATE_ENABLE           BIT(2)

#define SUN6I_CHAN_BASE                 0x100U
#define SUN6I_CHAN_STRIDE               0x40U
#define SUN6I_CHAN_ENABLE               0x00U
#define SUN6I_CHAN_PAUSE                0x04U
#define SUN6I_CHAN_LLI                  0x08U
#define SUN6I_CHAN_CURRENT_CFG          0x0cU
#define SUN6I_CHAN_CURRENT_SRC          0x10U
#define SUN6I_CHAN_CURRENT_DST          0x14U
#define SUN6I_CHAN_CURRENT_COUNT        0x18U
#define SUN6I_CHAN_CURRENT_PARA         0x1cU
#define SUN6I_CHAN_START                BIT(0)
#define SUN6I_CHAN_PAUSED               BIT(1)

#define SUN6I_CFG_SRC_DRQ_A31(v)        ((uint32_t)(v)&0x1fU)
#define SUN6I_CFG_SRC_DRQ_H6(v)         ((uint32_t)(v)&0x3fU)
#define SUN6I_CFG_SRC_MODE_A31(v)       (((uint32_t)(v)&1U)<<5)
#define SUN6I_CFG_SRC_MODE_H6(v)        (((uint32_t)(v)&1U)<<8)
#define SUN6I_CFG_SRC_BURST_A31(v)      (((uint32_t)(v)&3U)<<7)
#define SUN6I_CFG_SRC_BURST_H3(v)       (((uint32_t)(v)&3U)<<6)
#define SUN6I_CFG_SRC_WIDTH(v)          (((uint32_t)(v)&3U)<<9)
#define SUN6I_CFG_DST_DRQ_A31(v)        (SUN6I_CFG_SRC_DRQ_A31(v)<<16)
#define SUN6I_CFG_DST_DRQ_H6(v)         (SUN6I_CFG_SRC_DRQ_H6(v)<<16)
#define SUN6I_CFG_DST_MODE_A31(v)       (SUN6I_CFG_SRC_MODE_A31(v)<<16)
#define SUN6I_CFG_DST_MODE_H6(v)        (SUN6I_CFG_SRC_MODE_H6(v)<<16)
#define SUN6I_CFG_DST_BURST_A31(v)      (SUN6I_CFG_SRC_BURST_A31(v)<<16)
#define SUN6I_CFG_DST_BURST_H3(v)       (SUN6I_CFG_SRC_BURST_H3(v)<<16)
#define SUN6I_CFG_DST_WIDTH(v)          (SUN6I_CFG_SRC_WIDTH(v)<<16)

#define SUN6I_LLI_LAST                  0xfffff800U
#define SUN6I_LLI_WAIT                  8U
#define SUN6I_DRQ_SDRAM                 1U
#define SUN6I_MODE_LINEAR               0U
#define SUN6I_MODE_IO                   1U
#define SUN6I_LLI_MAX_BYTES             0x01fffff8U
#define SUN6I_MAX_LLIS                  65536U
#define SUN6I_SRC_HIGH(v)               (((uint32_t)(v)&3U)<<16)
#define SUN6I_DST_HIGH(v)               (((uint32_t)(v)&3U)<<18)
#define SUN6I_STATUS_HISTORY            16U

typedef struct sun6i_dma sun6i_dma;
typedef struct sun6i_dma_chan sun6i_dma_chan;
typedef struct sun6i_dma_desc sun6i_dma_desc;

typedef struct sun6i_dma_config{
	unsigned channels;
	unsigned requests;
	unsigned vchans;
	unsigned max_drq;
	uint32_t src_bursts;
	uint32_t dst_bursts;
	uint32_t src_widths;
	uint32_t dst_widths;
	unsigned autogate;
	bool h3_burst;
	bool h6_drq;
	bool h6_mode;
	bool high_addr;
	bool mbus_clock;
}sun6i_dma_config;

typedef struct sun6i_dma_lli{
	uint32_t cfg;
	uint32_t src;
	uint32_t dst;
	uint32_t len;
	uint32_t para;
	uint32_t next;
}sun6i_dma_lli;

typedef struct sun6i_dma_history{
	dma_cookie_t cookie;
	dma_status status;
	size_t residue;
	size_t transferred;
}sun6i_dma_history;

struct sun6i_dma_desc{
	dma_async_tx_descriptor tx;
	sun6i_dma_desc*next;
	sun6i_dma_lli*lli;
	dma_addr_t lli_dma;
	size_t lli_bytes;
	size_t total;
	size_t period;
	unsigned lli_count;
	unsigned flags;
	bool cyclic;
};

typedef struct sun6i_dma_pchan{
	sun6i_dma_chan*owner;
}sun6i_dma_pchan;

struct sun6i_dma_chan{
	sun6i_dma*controller;
	dma_chan*chan;
	dma_slave_config config;
	sun6i_dma_desc*pending_head;
	sun6i_dma_desc*pending_tail;
	sun6i_dma_desc*active;
	sun6i_dma_chan*ready_next;
	sun6i_dma_history history[SUN6I_STATUS_HISTORY];
	unsigned pchan;
	unsigned history_next;
	unsigned history_count;
	bool configured;
	bool paused;
	bool ready;
};

struct sun6i_dma{
	device*dev;
	const sun6i_dma_config*cfg;
	uint8_t*base;
	size_t size;
	clk*clock;
	clk*mbus_clock;
	reset_control*reset;
	unsigned irq;
	unsigned pchan_count;
	unsigned vchan_count;
	unsigned max_request;
	unsigned irq_groups;
	irq_type irq_type;
	sun6i_dma_pchan*pchans;
	sun6i_dma_chan*vchans;
	sun6i_dma_chan*ready_head;
	sun6i_dma_chan*ready_tail;
	dma_device engine;
	spinlock lock;
	sun6i_dma_desc*retired;
	work_struct retire_work;
	bool clock_enabled;
	bool mbus_enabled;
	bool reset_deasserted;
	bool irq_registered;
	bool irq_enabled;
	bool removing;
};

typedef struct sun6i_callback{
	dma_async_callback callback;
	void*parameter;
}sun6i_callback;

static inline uint32_t sun6i_read(sun6i_dma*d,unsigned offset){
	return mmio_read32(d->base+offset);
}

static inline void sun6i_write(sun6i_dma*d,unsigned offset,uint32_t value){
	mmio_write32(d->base+offset,value);
}

static inline unsigned sun6i_chan_offset(unsigned id,unsigned offset){
	return SUN6I_CHAN_BASE+id*SUN6I_CHAN_STRIDE+offset;
}

static inline uint32_t sun6i_chan_read(sun6i_dma*d,unsigned id,unsigned offset){
	return sun6i_read(d,sun6i_chan_offset(id,offset));
}

static inline void sun6i_chan_write(sun6i_dma*d,unsigned id,unsigned offset,uint32_t value){
	sun6i_write(d,sun6i_chan_offset(id,offset),value);
}

extern sun6i_dma_chan*sun6i_channel(dma_chan*chan);
extern void sun6i_desc_append(sun6i_dma_desc**head,sun6i_dma_desc**tail,sun6i_dma_desc*desc);
extern sun6i_dma_desc*sun6i_desc_pop(sun6i_dma_desc**head,sun6i_dma_desc**tail);
extern void sun6i_free_desc(sun6i_dma_desc*desc);
extern void sun6i_free_list(sun6i_dma_desc*head);
extern void sun6i_retire_list(sun6i_dma*d,sun6i_dma_desc*head,bool callbacks);
extern void sun6i_retire_work(work_struct*work);

extern dma_async_tx_descriptor*sun6i_prep_memcpy(dma_chan*chan,dma_addr_t dst,dma_addr_t src,size_t length,unsigned flags);
extern int sun6i_alloc_chan(dma_chan*chan);
extern int sun6i_config(dma_chan*chan,const dma_slave_config*config);
extern dma_async_tx_descriptor*sun6i_prep_slave_sg(dma_chan*chan,const dma_sg*sg,unsigned sg_count,dma_transfer_direction direction,unsigned flags);
extern dma_async_tx_descriptor*sun6i_prep_cyclic(dma_chan*chan,dma_addr_t buffer,size_t length,size_t period,dma_transfer_direction direction,unsigned flags);
extern int sun6i_free_descriptor(dma_async_tx_descriptor*tx);

extern void sun6i_ready_add_locked(sun6i_dma*d,sun6i_dma_chan*state);
extern void sun6i_release_pchan_locked(sun6i_dma*d,unsigned id);
extern void sun6i_schedule_locked(sun6i_dma*d);
extern void sun6i_record_locked(sun6i_dma_chan*state,sun6i_dma_desc*desc,dma_status status,size_t residue);

extern bool sun6i_dma_irq_handler(unsigned irq,void*arg);
extern dma_chan*sun6i_xlate(dma_device*engine,const uint32_t*args,unsigned count);
extern void sun6i_mask_hardware(sun6i_dma*d);
extern const dma_device_ops sun6i_dma_ops;

#endif
