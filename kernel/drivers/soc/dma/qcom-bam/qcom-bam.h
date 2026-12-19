/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef KERNEL_DRIVERS_SOC_DMA_QCOM_BAM_QCOM_BAM_H
#define KERNEL_DRIVERS_SOC_DMA_QCOM_BAM_QCOM_BAM_H

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/log.h>
#include<kernel/core/irq.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/workqueue.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/dma.h>
#include<kernel/soc/dma-handoff.h>
#include<platform.h>

#define BAM_MAX_CHANNELS          31U
#define BAM_DESC_FIFO_BYTES       (32U*1024U)
#define BAM_FIFO_BYTES            (BAM_DESC_FIFO_BYTES-8U)
#define BAM_RING_ENTRIES          (BAM_FIFO_BYTES/8U)
#define BAM_MAX_DESC_BYTES        BAM_FIFO_BYTES

#define BAM_SW_RST                BIT(0)
#define BAM_EN                    BIT(1)
#define BAM_IRQ_BIT               BIT(31)
#define BAM_ERROR_EN              BIT(2)
#define BAM_HRESP_ERR_EN          BIT(1)
#define BAM_GLOBAL_IRQ_MASK       (BAM_ERROR_EN|BAM_HRESP_ERR_EN)
#define BAM_DEFAULT_THRESHOLD     4U

#define BAM_PIPE_EN               BIT(1)
#define BAM_PIPE_DIRECTION        BIT(3)
#define BAM_PIPE_SYS_MODE         BIT(5)
#define BAM_PIPE_IRQ_PROCESSED    BIT(0)
#define BAM_PIPE_IRQ_OUT_DESC     BIT(3)
#define BAM_PIPE_IRQ_ERROR        BIT(4)
#define BAM_PIPE_IRQ_END          BIT(5)
#define BAM_PIPE_IRQ_DEFAULT      (BAM_PIPE_IRQ_PROCESSED|BAM_PIPE_IRQ_ERROR|BAM_PIPE_IRQ_END)
#define BAM_PIPE_OFFSET_MASK      0xffffU

#define BAM_DESC_INT              BIT(15)
#define BAM_DESC_EOT              BIT(14)
#define BAM_DESC_NWD              BIT(12)
#define BAM_DESC_CMD              BIT(11)

#define BAM_PIPE_CNFG             BIT(2)
#define BAM_NO_EXT_P_RST          BIT(12)
#define BAM_IBC_DISABLE           BIT(13)
#define BAM_SB_CLK_REQ            BIT(14)
#define BAM_PSM_CSW_REQ           BIT(15)
#define BAM_PSM_P_RES             BIT(16)
#define BAM_AU_P_RES              BIT(17)
#define BAM_SI_P_RES              BIT(18)
#define BAM_WB_P_RES              BIT(19)
#define BAM_WB_BLK_CSW            BIT(20)
#define BAM_WB_CSW_ACK_IDL        BIT(21)
#define BAM_WB_RETR_SVPNT         BIT(22)
#define BAM_WB_DSC_AVL_P_RST      BIT(23)
#define BAM_REG_P_EN              BIT(24)
#define BAM_PSM_P_HD_DATA         BIT(25)
#define BAM_AU_ACCUMED            BIT(26)
#define BAM_CMD_ENABLE            BIT(27)
#define BAM_CNFG_DEFAULT \
	(BAM_PIPE_CNFG|BAM_NO_EXT_P_RST|BAM_IBC_DISABLE|BAM_SB_CLK_REQ|BAM_PSM_CSW_REQ|BAM_PSM_P_RES|BAM_AU_P_RES|BAM_SI_P_RES| \
	BAM_WB_P_RES|BAM_WB_BLK_CSW|BAM_WB_CSW_ACK_IDL|BAM_WB_RETR_SVPNT|BAM_WB_DSC_AVL_P_RST|BAM_REG_P_EN|BAM_PSM_P_HD_DATA| \
	BAM_AU_ACCUMED|BAM_CMD_ENABLE)

typedef enum bam_reg{
	BAM_CTRL,
	BAM_REVISION,
	BAM_NUM_PIPES,
	BAM_DESC_CNT_TRSHLD,
	BAM_IRQ_SRCS,
	BAM_IRQ_SRCS_MSK,
	BAM_IRQ_SRCS_UNMASKED,
	BAM_IRQ_STTS,
	BAM_IRQ_CLR,
	BAM_IRQ_EN,
	BAM_CNFG_BITS,
	BAM_IRQ_SRCS_EE,
	BAM_IRQ_SRCS_MSK_EE,
	BAM_P_CTRL,
	BAM_P_RST,
	BAM_P_HALT,
	BAM_P_IRQ_STTS,
	BAM_P_IRQ_CLR,
	BAM_P_IRQ_EN,
	BAM_P_EVNT_DEST_ADDR,
	BAM_P_EVNT_REG,
	BAM_P_SW_OFSTS,
	BAM_P_DATA_FIFO_ADDR,
	BAM_P_DESC_FIFO_ADDR,
	BAM_P_EVNT_GEN_TRSHLD,
	BAM_P_FIFO_SIZES,
	BAM_REG_COUNT,
}bam_reg;

typedef struct bam_reg_offset{
	uint32_t base;
	uint32_t pipe_mult;
	uint32_t event_mult;
	uint32_t ee_mult;
}bam_reg_offset;

typedef struct __attribute__((packed)) bam_hw_desc{
	uint32_t address;
	uint16_t size;
	uint16_t flags;
}bam_hw_desc;

static_assert(sizeof(bam_hw_desc)==8,"BAM descriptor size mismatch");

typedef struct bam_desc bam_desc;
typedef struct bam_channel bam_channel;
typedef struct bam_device bam_device;

struct bam_desc{
	dma_async_tx_descriptor tx;
	bam_desc*next;
	dma_transfer_direction direction;
	size_t length;
	unsigned count;
	unsigned index;
	unsigned loaded;
	uint16_t final_flags;
	bam_hw_desc hw[];
};

struct bam_channel{
	bam_device*bam;
	unsigned id;
	spinlock lock;
	dma_slave_config config;
	bam_hw_desc*fifo;
	dma_addr_t fifo_dma;
	bam_desc*pending_head;
	bam_desc*pending_tail;
	bam_desc*active_head;
	bam_desc*active_tail;
	/* Finished in the interrupt; their callbacks run and they are freed from retire_work. */
	bam_desc*retired_head;
	bam_desc*retired_tail;
	work_struct retire_work;
	dma_cookie_t completed_cookie;
	dma_cookie_t error_first;
	dma_cookie_t error_last;
	unsigned head;
	unsigned tail;
	unsigned used;
	bool initialized;
	bool configured;
	bool config_dirty;
	bool paused;
	bool terminating;
	dma_transfer_direction hw_direction;
};

struct bam_device{
	device*dev;
	uint8_t*base;
	size_t size;
	const bam_reg_offset*layout;
	clk*clock;
	unsigned irq;
	uint32_t ee;
	uint32_t num_ees;
	unsigned channel_count;
	unsigned active_channels;
	bool controlled_remotely;
	bool powered_remotely;
	bool irq_registered;
	spinlock hw_lock;
	dma_device engine;
	device_dma_handoff handoff;
	bam_channel*channels;
};

extern const bam_reg_offset bam_v1_3[BAM_REG_COUNT];
extern const bam_reg_offset bam_v1_4[BAM_REG_COUNT];
extern const bam_reg_offset bam_v1_7[BAM_REG_COUNT];
extern const bam_reg_offset bam_v2_0[BAM_REG_COUNT];

extern uint16_t bam_le16(uint16_t value);
extern uint32_t bam_le32(uint32_t value);
extern size_t bam_register_offset(const bam_device*bam,unsigned pipe,bam_reg reg);
extern bool bam_owns_global_reset(const bam_device*bam);
extern uint32_t bam_read(const bam_device*bam,unsigned pipe,bam_reg reg);
extern void bam_write(const bam_device*bam,unsigned pipe,bam_reg reg,uint32_t value);
extern bool bam_register_valid(const bam_device*bam,unsigned pipe,bam_reg reg);
extern void bam_reset(bam_device*bam);
extern void bam_reset_channel(bam_channel*channel);
extern void bam_init_channel(bam_channel*channel,dma_transfer_direction direction);

extern void bam_free_list(bam_desc*head,bool callbacks);
extern void bam_retire_locked(bam_channel*channel,bam_desc*head);
extern void bam_retire(bam_channel*channel,bam_desc*head);
extern void bam_retire_work(work_struct*work);
extern void bam_start_locked(bam_channel*channel);
extern int bam_alloc_chan(dma_chan*chan);
extern void bam_free_chan(dma_chan*chan);
extern int bam_config(dma_chan*chan,const dma_slave_config*config);
extern dma_async_tx_descriptor*bam_prep_slave_sg(dma_chan*chan,const dma_sg*sg,unsigned sg_len,dma_transfer_direction direction,unsigned flags);
extern int bam_free_descriptor(dma_async_tx_descriptor*tx);
extern dma_cookie_t bam_submit(dma_async_tx_descriptor*tx);
extern void bam_issue_pending(dma_chan*chan);
extern int bam_terminate(dma_chan*chan);
extern int bam_pause(dma_chan*chan);
extern int bam_resume(dma_chan*chan);
extern dma_status bam_tx_status(dma_chan*chan,dma_cookie_t cookie,dma_tx_state*state);

extern bool bam_irq(unsigned irq,void*arg);

#endif
