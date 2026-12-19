/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Qualcomm BAM DMA register layouts and hardware control.
 */

#define TAG "qcom-bam-dma"
#include"qcom-bam.h"

#define BAM_REG_OFFSET(_base,_pipe,_event,_ee) {.base=(_base),.pipe_mult=(_pipe),.event_mult=(_event),.ee_mult=(_ee)}

const bam_reg_offset bam_v1_3[BAM_REG_COUNT]={
	[BAM_CTRL]=BAM_REG_OFFSET(0x0f80,0,0,0),
	[BAM_REVISION]=BAM_REG_OFFSET(0x0f84,0,0,0),
	[BAM_NUM_PIPES]=BAM_REG_OFFSET(0x0fbc,0,0,0),
	[BAM_DESC_CNT_TRSHLD]=BAM_REG_OFFSET(0x0f88,0,0,0),
	[BAM_IRQ_SRCS]=BAM_REG_OFFSET(0x0f8c,0,0,0),
	[BAM_IRQ_SRCS_MSK]=BAM_REG_OFFSET(0x0f90,0,0,0),
	[BAM_IRQ_SRCS_UNMASKED]=BAM_REG_OFFSET(0x0fb0,0,0,0),
	[BAM_IRQ_STTS]=BAM_REG_OFFSET(0x0f94,0,0,0),
	[BAM_IRQ_CLR]=BAM_REG_OFFSET(0x0f98,0,0,0),
	[BAM_IRQ_EN]=BAM_REG_OFFSET(0x0f9c,0,0,0),
	[BAM_CNFG_BITS]=BAM_REG_OFFSET(0x0ffc,0,0,0),
	[BAM_IRQ_SRCS_EE]=BAM_REG_OFFSET(0x1800,0,0,0x80),
	[BAM_IRQ_SRCS_MSK_EE]=BAM_REG_OFFSET(0x1804,0,0,0x80),
	[BAM_P_CTRL]=BAM_REG_OFFSET(0x0000,0x80,0,0),
	[BAM_P_RST]=BAM_REG_OFFSET(0x0004,0x80,0,0),
	[BAM_P_HALT]=BAM_REG_OFFSET(0x0008,0x80,0,0),
	[BAM_P_IRQ_STTS]=BAM_REG_OFFSET(0x0010,0x80,0,0),
	[BAM_P_IRQ_CLR]=BAM_REG_OFFSET(0x0014,0x80,0,0),
	[BAM_P_IRQ_EN]=BAM_REG_OFFSET(0x0018,0x80,0,0),
	[BAM_P_EVNT_DEST_ADDR]=BAM_REG_OFFSET(0x102c,0,0x40,0),
	[BAM_P_EVNT_REG]=BAM_REG_OFFSET(0x1018,0,0x40,0),
	[BAM_P_SW_OFSTS]=BAM_REG_OFFSET(0x1000,0,0x40,0),
	[BAM_P_DATA_FIFO_ADDR]=BAM_REG_OFFSET(0x1024,0,0x40,0),
	[BAM_P_DESC_FIFO_ADDR]=BAM_REG_OFFSET(0x101c,0,0x40,0),
	[BAM_P_EVNT_GEN_TRSHLD]=BAM_REG_OFFSET(0x1028,0,0x40,0),
	[BAM_P_FIFO_SIZES]=BAM_REG_OFFSET(0x1020,0,0x40,0),
};

const bam_reg_offset bam_v1_4[BAM_REG_COUNT]={
	[BAM_CTRL]=BAM_REG_OFFSET(0x0000,0,0,0),
	[BAM_REVISION]=BAM_REG_OFFSET(0x0004,0,0,0),
	[BAM_NUM_PIPES]=BAM_REG_OFFSET(0x003c,0,0,0),
	[BAM_DESC_CNT_TRSHLD]=BAM_REG_OFFSET(0x0008,0,0,0),
	[BAM_IRQ_SRCS]=BAM_REG_OFFSET(0x000c,0,0,0),
	[BAM_IRQ_SRCS_MSK]=BAM_REG_OFFSET(0x0010,0,0,0),
	[BAM_IRQ_SRCS_UNMASKED]=BAM_REG_OFFSET(0x0030,0,0,0),
	[BAM_IRQ_STTS]=BAM_REG_OFFSET(0x0014,0,0,0),
	[BAM_IRQ_CLR]=BAM_REG_OFFSET(0x0018,0,0,0),
	[BAM_IRQ_EN]=BAM_REG_OFFSET(0x001c,0,0,0),
	[BAM_CNFG_BITS]=BAM_REG_OFFSET(0x007c,0,0,0),
	[BAM_IRQ_SRCS_EE]=BAM_REG_OFFSET(0x0800,0,0,0x80),
	[BAM_IRQ_SRCS_MSK_EE]=BAM_REG_OFFSET(0x0804,0,0,0x80),
	[BAM_P_CTRL]=BAM_REG_OFFSET(0x1000,0x1000,0,0),
	[BAM_P_RST]=BAM_REG_OFFSET(0x1004,0x1000,0,0),
	[BAM_P_HALT]=BAM_REG_OFFSET(0x1008,0x1000,0,0),
	[BAM_P_IRQ_STTS]=BAM_REG_OFFSET(0x1010,0x1000,0,0),
	[BAM_P_IRQ_CLR]=BAM_REG_OFFSET(0x1014,0x1000,0,0),
	[BAM_P_IRQ_EN]=BAM_REG_OFFSET(0x1018,0x1000,0,0),
	[BAM_P_EVNT_DEST_ADDR]=BAM_REG_OFFSET(0x182c,0,0x1000,0),
	[BAM_P_EVNT_REG]=BAM_REG_OFFSET(0x1818,0,0x1000,0),
	[BAM_P_SW_OFSTS]=BAM_REG_OFFSET(0x1800,0,0x1000,0),
	[BAM_P_DATA_FIFO_ADDR]=BAM_REG_OFFSET(0x1824,0,0x1000,0),
	[BAM_P_DESC_FIFO_ADDR]=BAM_REG_OFFSET(0x181c,0,0x1000,0),
	[BAM_P_EVNT_GEN_TRSHLD]=BAM_REG_OFFSET(0x1828,0,0x1000,0),
	[BAM_P_FIFO_SIZES]=BAM_REG_OFFSET(0x1820,0,0x1000,0),
};

const bam_reg_offset bam_v1_7[BAM_REG_COUNT]={
	[BAM_CTRL]=BAM_REG_OFFSET(0x00000,0,0,0),
	[BAM_REVISION]=BAM_REG_OFFSET(0x01000,0,0,0),
	[BAM_NUM_PIPES]=BAM_REG_OFFSET(0x01008,0,0,0),
	[BAM_DESC_CNT_TRSHLD]=BAM_REG_OFFSET(0x00008,0,0,0),
	[BAM_IRQ_SRCS]=BAM_REG_OFFSET(0x03010,0,0,0),
	[BAM_IRQ_SRCS_MSK]=BAM_REG_OFFSET(0x03014,0,0,0),
	[BAM_IRQ_SRCS_UNMASKED]=BAM_REG_OFFSET(0x03018,0,0,0),
	[BAM_IRQ_STTS]=BAM_REG_OFFSET(0x00014,0,0,0),
	[BAM_IRQ_CLR]=BAM_REG_OFFSET(0x00018,0,0,0),
	[BAM_IRQ_EN]=BAM_REG_OFFSET(0x0001c,0,0,0),
	[BAM_CNFG_BITS]=BAM_REG_OFFSET(0x0007c,0,0,0),
	[BAM_IRQ_SRCS_EE]=BAM_REG_OFFSET(0x03000,0,0,0x1000),
	[BAM_IRQ_SRCS_MSK_EE]=BAM_REG_OFFSET(0x03004,0,0,0x1000),
	[BAM_P_CTRL]=BAM_REG_OFFSET(0x13000,0x1000,0,0),
	[BAM_P_RST]=BAM_REG_OFFSET(0x13004,0x1000,0,0),
	[BAM_P_HALT]=BAM_REG_OFFSET(0x13008,0x1000,0,0),
	[BAM_P_IRQ_STTS]=BAM_REG_OFFSET(0x13010,0x1000,0,0),
	[BAM_P_IRQ_CLR]=BAM_REG_OFFSET(0x13014,0x1000,0,0),
	[BAM_P_IRQ_EN]=BAM_REG_OFFSET(0x13018,0x1000,0,0),
	[BAM_P_EVNT_DEST_ADDR]=BAM_REG_OFFSET(0x1382c,0,0x1000,0),
	[BAM_P_EVNT_REG]=BAM_REG_OFFSET(0x13818,0,0x1000,0),
	[BAM_P_SW_OFSTS]=BAM_REG_OFFSET(0x13800,0,0x1000,0),
	[BAM_P_DATA_FIFO_ADDR]=BAM_REG_OFFSET(0x13824,0,0x1000,0),
	[BAM_P_DESC_FIFO_ADDR]=BAM_REG_OFFSET(0x1381c,0,0x1000,0),
	[BAM_P_EVNT_GEN_TRSHLD]=BAM_REG_OFFSET(0x13828,0,0x1000,0),
	[BAM_P_FIFO_SIZES]=BAM_REG_OFFSET(0x13820,0,0x1000,0),
};

const bam_reg_offset bam_v2_0[BAM_REG_COUNT]={
	[BAM_CTRL]=BAM_REG_OFFSET(0x00000,0,0,0),
	[BAM_REVISION]=BAM_REG_OFFSET(0x01000,0,0,0),
	[BAM_NUM_PIPES]=BAM_REG_OFFSET(0x01008,0,0,0),
	[BAM_DESC_CNT_TRSHLD]=BAM_REG_OFFSET(0x00008,0,0,0),
	[BAM_IRQ_SRCS]=BAM_REG_OFFSET(0x03010,0,0,0),
	[BAM_IRQ_SRCS_MSK]=BAM_REG_OFFSET(0x03014,0,0,0),
	[BAM_IRQ_SRCS_UNMASKED]=BAM_REG_OFFSET(0x03018,0,0,0),
	[BAM_IRQ_STTS]=BAM_REG_OFFSET(0x00014,0,0,0),
	[BAM_IRQ_CLR]=BAM_REG_OFFSET(0x00018,0,0,0),
	[BAM_IRQ_EN]=BAM_REG_OFFSET(0x0001c,0,0,0),
	[BAM_CNFG_BITS]=BAM_REG_OFFSET(0x0007c,0,0,0),
	[BAM_IRQ_SRCS_EE]=BAM_REG_OFFSET(0x03000,0,0,0x1000),
	[BAM_IRQ_SRCS_MSK_EE]=BAM_REG_OFFSET(0x03004,0,0,0x1000),
	[BAM_P_CTRL]=BAM_REG_OFFSET(0x0c000,0x1000,0,0),
	[BAM_P_RST]=BAM_REG_OFFSET(0x0c004,0x1000,0,0),
	[BAM_P_HALT]=BAM_REG_OFFSET(0x0c008,0x1000,0,0),
	[BAM_P_IRQ_STTS]=BAM_REG_OFFSET(0x0c010,0x1000,0,0),
	[BAM_P_IRQ_CLR]=BAM_REG_OFFSET(0x0c014,0x1000,0,0),
	[BAM_P_IRQ_EN]=BAM_REG_OFFSET(0x0c018,0x1000,0,0),
	[BAM_P_EVNT_DEST_ADDR]=BAM_REG_OFFSET(0x0c82c,0,0x1000,0),
	[BAM_P_EVNT_REG]=BAM_REG_OFFSET(0x0c818,0,0x1000,0),
	[BAM_P_SW_OFSTS]=BAM_REG_OFFSET(0x0c800,0,0x1000,0),
	[BAM_P_DATA_FIFO_ADDR]=BAM_REG_OFFSET(0x0c824,0,0x1000,0),
	[BAM_P_DESC_FIFO_ADDR]=BAM_REG_OFFSET(0x0c81c,0,0x1000,0),
	[BAM_P_EVNT_GEN_TRSHLD]=BAM_REG_OFFSET(0x0c828,0,0x1000,0),
	[BAM_P_FIFO_SIZES]=BAM_REG_OFFSET(0x0c820,0,0x1000,0),
};

#undef BAM_REG_OFFSET

uint16_t bam_le16(uint16_t value){
#if __BYTE_ORDER__==__ORDER_LITTLE_ENDIAN__
	return value;
#else
	return __builtin_bswap16(value);
#endif
}

uint32_t bam_le32(uint32_t value){
#if __BYTE_ORDER__==__ORDER_LITTLE_ENDIAN__
	return value;
#else
	return __builtin_bswap32(value);
#endif
}

size_t bam_register_offset(const bam_device*bam,unsigned pipe,bam_reg reg){
	const bam_reg_offset*offset=&bam->layout[reg];
	return (size_t)offset->base+(size_t)offset->pipe_mult*pipe+
		(size_t)offset->event_mult*pipe+(size_t)offset->ee_mult*bam->ee;
}

uint32_t bam_read(const bam_device*bam,unsigned pipe,bam_reg reg){
	return mmio_read32(bam->base+bam_register_offset(bam,pipe,reg));
}

void bam_write(const bam_device*bam,unsigned pipe,bam_reg reg,uint32_t value){
	mmio_write32(bam->base+bam_register_offset(bam,pipe,reg),value);
}

bool bam_register_valid(const bam_device*bam,unsigned pipe,bam_reg reg){
	size_t offset=bam_register_offset(bam,pipe,reg);
	return offset<=bam->size&&bam->size-offset>=sizeof(uint32_t);
}

void bam_reset(bam_device*bam){
	uint32_t value=bam_read(bam,0,BAM_CTRL);
	bam_write(bam,0,BAM_CTRL,value|BAM_SW_RST);
	bam_write(bam,0,BAM_CTRL,value&~BAM_SW_RST);
	mem_barrier();
	bam_write(bam,0,BAM_CTRL,(value&~BAM_SW_RST)|BAM_EN);
	bam_write(bam,0,BAM_DESC_CNT_TRSHLD,BAM_DEFAULT_THRESHOLD);
	bam_write(bam,0,BAM_CNFG_BITS,BAM_CNFG_DEFAULT);
	bam_write(bam,0,BAM_IRQ_EN,BAM_GLOBAL_IRQ_MASK);
	bam_write(bam,0,BAM_IRQ_SRCS_MSK_EE,BAM_IRQ_BIT);
}

void bam_reset_channel(bam_channel*channel){
	bam_device*bam=channel->bam;
	bam_write(bam,channel->id,BAM_P_RST,1);
	bam_write(bam,channel->id,BAM_P_RST,0);
	mem_barrier();
	channel->initialized=false;
	channel->head=0;
	channel->tail=0;
	channel->used=0;
}

void bam_init_channel(bam_channel*channel,dma_transfer_direction direction){
	bam_device*bam=channel->bam;
	uint32_t value;
	bam_reset_channel(channel);
	bam_write(bam,channel->id,BAM_P_DESC_FIFO_ADDR,(uint32_t)channel->fifo_dma);
	bam_write(bam,channel->id,BAM_P_FIFO_SIZES,BAM_FIFO_BYTES);
	bam_write(bam,channel->id,BAM_P_IRQ_EN,BAM_PIPE_IRQ_DEFAULT);
	spinlock_lock(&bam->hw_lock);
	value=bam_read(bam,0,BAM_IRQ_SRCS_MSK_EE)|BIT(channel->id);
	bam_write(bam,0,BAM_IRQ_SRCS_MSK_EE,value);
	spinlock_unlock(&bam->hw_lock);
	mem_barrier();
	value=BAM_PIPE_EN|BAM_PIPE_SYS_MODE;
	if(direction==DMA_DEV_TO_MEM)value|=BAM_PIPE_DIRECTION;
	bam_write(bam,channel->id,BAM_P_CTRL,value);
	channel->hw_direction=direction;
	channel->initialized=true;
}
