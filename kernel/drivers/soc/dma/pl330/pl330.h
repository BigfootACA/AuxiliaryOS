/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef KERNEL_DRIVERS_SOC_DMA_PL330_PL330_H
#define KERNEL_DRIVERS_SOC_DMA_PL330_PL330_H

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/log.h>
#include<kernel/core/irq.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/dma.h>
#include<kernel/soc/reset.h>
#include<kernel/soc/clock.h>
#include<platform.h>

#define PL330_MAX_CHANNELS       8U
#define PL330_MAX_IRQS           32U
#define PL330_MAX_BURST          16U
#define PL330_MCODE_SIZE         512U
#define PL330_POLL_SPINS         10000U
#define PL330_STATUS_HISTORY     16U

#define PL330_DS                 0x000U
#define PL330_INTEN              0x020U
#define PL330_ES                 0x024U
#define PL330_INTCLR             0x02cU
#define PL330_FSM                0x030U
#define PL330_FSC                0x034U
#define PL330_CS(n)              (0x100U+(n)*8U)
#define PL330_CPC(n)             (0x104U+(n)*8U)
#define PL330_SA(n)              (0x400U+(n)*0x20U)
#define PL330_DA(n)              (0x404U+(n)*0x20U)
#define PL330_DBGSTATUS          0xd00U
#define PL330_DBGCMD             0xd04U
#define PL330_DBGINST0           0xd08U
#define PL330_DBGINST1           0xd0cU
#define PL330_CR0                0xe00U
#define PL330_CR3                0xe0cU
#define PL330_CR4                0xe10U
#define PL330_CRD                0xe14U

#define PL330_STATE_MASK         0x0fU
#define PL330_STATE_STOPPED      0x00U
#define PL330_STATE_WFP          0x07U
#define PL330_STATE_FAULTING     0x0fU

#define PL330_CR0_PERIPH_REQ     BIT(0)
#define PL330_CR0_MANAGER_NS     BIT(2)
#define PL330_CR0_CHAN_SHIFT     4U
#define PL330_CR0_CHAN_MASK      0x7U
#define PL330_CR0_PERIPH_SHIFT   12U
#define PL330_CR0_PERIPH_MASK    0x1fU
#define PL330_CR0_EVENT_SHIFT    17U
#define PL330_CR0_EVENT_MASK     0x1fU
#define PL330_CRD_WIDTH_MASK     0x7U
#define PL330_CRD_DEPTH_SHIFT    20U
#define PL330_CRD_DEPTH_MASK     0x3ffU
#define PL330_AMBA_CID           0xb105f00dU
#define PL330_PERIPH_REV_SHIFT   20U
#define PL330_PERIPH_REV_MASK    0x0fU
#define PL330_PERIPH_REV_R1P0    1U

#define PL330_CMD_END            0x00U
#define PL330_CMD_KILL           0x01U
#define PL330_CMD_LD             0x04U
#define PL330_CMD_ST             0x08U
#define PL330_CMD_RMB            0x12U
#define PL330_CMD_WMB            0x13U
#define PL330_CMD_LP             0x20U
#define PL330_CMD_LDP            0x25U
#define PL330_CMD_LPEND          0x28U
#define PL330_CMD_STP            0x29U
#define PL330_CMD_WFP            0x30U
#define PL330_CMD_SEV            0x34U
#define PL330_CMD_FLUSHP         0x35U
#define PL330_CMD_GO             0xa0U
#define PL330_CMD_MOV            0xbcU

#define PL330_MOV_SAR            0U
#define PL330_MOV_CCR            1U
#define PL330_MOV_DAR            2U
#define PL330_CC_SRC_INC         BIT(0)
#define PL330_CC_DST_INC         BIT(14)
#define PL330_CC_SRC_NS          BIT(9)
#define PL330_CC_DST_NS          BIT(23)
#define PL330_CC_SRC_SIZE_SHIFT  1U
#define PL330_CC_SRC_LEN_SHIFT   4U
#define PL330_CC_DST_SIZE_SHIFT  15U
#define PL330_CC_DST_LEN_SHIFT   18U

typedef struct pl330_desc pl330_desc;
typedef struct pl330 pl330;
typedef struct pl330_channel pl330_channel;
typedef struct pl330_builder pl330_builder;

typedef enum pl330_condition{
	PL330_COND_SINGLE,
	PL330_COND_BURST,
	PL330_COND_ALWAYS,
}pl330_condition;

typedef struct pl330_segment{
	dma_addr_t src;
	dma_addr_t dst;
	size_t length;
	size_t program_offset;
	size_t program_length;
	dma_addr_t program_address;
	size_t code_start;
	size_t code_end;
	bool code_valid;
}pl330_segment;

typedef struct pl330_result{
	dma_cookie_t cookie;
	dma_status status;
	size_t residue;
	size_t transferred;
}pl330_result;

struct pl330_desc{
	dma_async_tx_descriptor tx;
	pl330_desc*next;
	dma_transfer_direction direction;
	unsigned request;
	unsigned width;
	unsigned burst_len;
	unsigned flags;
	size_t length;
	size_t period;
	size_t resume_offset;
	unsigned segment_count;
	unsigned periods;
	int error;
	bool cyclic;
	bool invoke_callback;
	uint64_t callback_epoch;
	size_t completion_code;
	pl330_segment segments[];
};

struct pl330_channel{
	pl330*controller;
	dma_chan*chan;
	dma_slave_config config;
	pl330_desc*pending_head;
	pl330_desc*pending_tail;
	pl330_desc*active;
	pl330_result history[PL330_STATUS_HISTORY];
	unsigned history_next;
	unsigned history_count;
	unsigned hw_channel;
	unsigned event;
	unsigned cyclic_callbacks;
	unsigned callback_inflight;
	uint64_t callback_epoch;
	size_t recovery_progress;
	wait_queue callback_wait;
	bool configured;
	bool running;
	bool paused;
	bool recovering;
};

struct pl330_builder{
	uint8_t*code;
	size_t offset;
};

struct pl330{
	device*dev;
	uint8_t*base;
	size_t size;
	clk*clock;
	reset_control*reset;
	reset_control*ocp_reset;
	unsigned irqs[PL330_MAX_IRQS];
	unsigned irq_count;
	unsigned channel_count;
	unsigned hw_channel_count;
	unsigned event_count;
	unsigned peripheral_count;
	unsigned bus_width;
	unsigned buffer_depth;
	bool manager_ns;
	bool broken_no_flushp;
	bool periph_burst;
	bool needs_barriers;
	bool clock_enabled;
	bool reset_deasserted;
	bool ocp_reset_deasserted;
	bool failed;
	bool hardware_available;
	bool manager_recovery;
	bool recovery_blocked;
	bool irqs_masked;
	bool worker_stopping;
	uint32_t recovery_channels;
	uint32_t irq_ns;
	uint32_t peripheral_ns;
	uint8_t event_owner[PL330_MAX_IRQS];
	pl330_desc*done_head;
	pl330_desc*done_tail;
	uint8_t*mcode;
	dma_addr_t mcode_dma;
	dma_device engine;
	dma_chan channels[PL330_MAX_CHANNELS];
	pl330_channel channel_state[PL330_MAX_CHANNELS];
	spinlock lock;
	mutex control_lock;
	wait_queue worker_wait;
	task*worker;
};

static inline uint32_t pl330_read(pl330*d,unsigned reg){
	return mmio_read32(d->base+reg);
}

static inline void pl330_write(pl330*d,unsigned reg,uint32_t value){
	mmio_write32(d->base+reg,value);
}

extern int pl330_emit_linear_segment(pl330_builder*b,pl330*d,const pl330_desc*desc,const pl330_segment*segment);
extern int pl330_emit_period_data(pl330_builder*b,pl330*d,const pl330_desc*desc);
extern int pl330_emit8(pl330_builder*b,uint8_t value);
extern int pl330_emit_mov(pl330_builder*b,uint8_t reg,uint32_t value);
extern int pl330_emit_lp(pl330_builder*b,unsigned loop,unsigned count);
extern int pl330_emit_lpend(pl330_builder*b,unsigned loop,size_t jump,bool forever);
extern int pl330_emit_peripheral(pl330_builder*b,uint8_t opcode,pl330_condition condition,unsigned request);
extern uint32_t pl330_ccr(pl330*d,const pl330_desc*desc,unsigned burst_len);
extern int pl330_build_mcode(pl330_channel*state,pl330_desc*desc,uint8_t*code);
extern int pl330_kill(pl330*d,bool manager,unsigned channel);
extern int pl330_wait_stopped(pl330*d,unsigned channel);
extern int pl330_start(pl330_channel*state);
extern void pl330_desc_append(pl330_desc**head,pl330_desc**tail,pl330_desc*desc);
extern pl330_desc*pl330_desc_pop(pl330_desc**head,pl330_desc**tail);
extern pl330_channel*pl330_get_channel(dma_chan*chan);
extern void pl330_record_result(pl330_channel*state,const pl330_desc*desc,dma_status status,size_t transferred);
extern void pl330_finish_list(pl330*d,pl330_desc*head);
extern void pl330_disable_event(pl330*d,unsigned id);
extern uint32_t pl330_count_mask(unsigned count);
extern void pl330_wake_worker_locked(pl330*d);
extern void pl330_queue_done_locked(pl330*d,pl330_channel*state,pl330_desc*desc,bool callback);
extern void pl330_isolate_locked(pl330*d);
extern void pl330_restore_irqs_locked(pl330*d);
extern size_t pl330_current_progress_locked(pl330_channel*state);
extern int pl330_reset_hardware(pl330*d,bool*ownership_safe);
extern bool pl330_worker_has_work_locked(pl330*d);
extern void pl330_recover(pl330*d);
extern void pl330_start_channel(pl330_channel*state);
extern int pl330_worker(void*argument);
extern bool pl330_irq(unsigned irq,void*arg);
extern int pl330_alloc_chan(dma_chan*chan);
extern void pl330_free_chan(dma_chan*chan);
extern int pl330_config(dma_chan*chan,const dma_slave_config*config);
extern dma_async_tx_descriptor*pl330_prep_memcpy(dma_chan*chan,dma_addr_t dst,dma_addr_t src,size_t len,unsigned flags);
extern dma_async_tx_descriptor*pl330_prep_slave_sg(dma_chan*chan,const dma_sg*sg,unsigned sg_len,dma_transfer_direction direction,unsigned flags);
extern dma_async_tx_descriptor*pl330_prep_dma_cyclic(
	dma_chan*chan,dma_addr_t buffer,size_t length,size_t period,dma_transfer_direction direction,unsigned flags
);
extern int pl330_free_descriptor(dma_async_tx_descriptor*tx);
extern dma_cookie_t pl330_submit(dma_async_tx_descriptor*tx);
extern void pl330_synchronize_callbacks(pl330_channel*state);
extern void pl330_issue_pending(dma_chan*chan);
extern int pl330_pause(dma_chan*chan);
extern int pl330_resume(dma_chan*chan);
extern dma_status pl330_tx_status(dma_chan*chan,dma_cookie_t cookie,dma_tx_state*txstate);
extern int pl330_terminate(dma_chan*chan);
extern int pl330_release_resources(pl330*d);
extern int pl330_probe(device*dev);

#endif
