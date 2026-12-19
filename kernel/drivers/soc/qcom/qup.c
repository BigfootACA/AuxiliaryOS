/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Qualcomm legacy QUP (BLSP) common resources and state machine, adapted
 * from Linux drivers/i2c/busses/i2c-qup.c and drivers/spi/spi-qup.c.
 */

#define TAG "qcom-qup"
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/task/task-api.h>
#include<kernel/time/timer.h>
#include<kernel/soc/qcom/qup.h>
#include<platform.h>

const qup_regs qup_v2_regs={
	.config=0x000,.state=0x004,.io_mode=0x008,.sw_reset=0x00c,
	.operational=0x018,.error_flags=0x01c,.error_flags_en=0x020,
	.operational_mask=0x028,.hw_version=0x030,
};

const qup_variant qup_v2={.name="v2",.regs=&qup_v2_regs,.n_val=7};

static const unsigned qup_block_sizes[]={4,16,32};

int qup_init(qup_device*qup,device*dev,const qup_variant*variant){
	if(!qup||!dev||!variant||!variant->regs)return EINVAL;
	if(!dev->res||dev->res->length>SIZE_MAX)return EINVAL;
	memzero(qup,sizeof(*qup));
	qup->dev=dev;
	qup->base=(uint8_t*)(uintptr_t)dev->res->base;
	qup->size=(size_t)dev->res->length;
	qup->variant=variant;
	return 0;
}

static int qup_get_clock(device*dev,const char*name,clk**out){
	*out=clk_get(dev,name);
	if(*out)return 0;
	return errno?errno:ENOENT;
}

static void qup_drop_resources(qup_device*qup){
	if(qup->icc)icc_put(qup->icc);
	if(qup->iface_clk)clk_put(qup->iface_clk);
	if(qup->core_clk)clk_put(qup->core_clk);
	qup->icc=NULL;
	qup->iface_clk=NULL;
	qup->core_clk=NULL;
	qup->resources=false;
}

int qup_resources_get(qup_device*qup){
	int r;
	if(!qup||!qup->dev)return EINVAL;
	if(qup->resources)return 0;
	/* Both clocks are required by the legacy QUP cores. */
	if((r=qup_get_clock(qup->dev,"core",&qup->core_clk))!=0)goto fail;
	if((r=qup_get_clock(qup->dev,"iface",&qup->iface_clk))!=0)goto fail;
	/* The single unnamed path is optional, as devm_of_icc_get(dev, NULL). */
	qup->icc=icc_get_optional(qup->dev,NULL);
	if(!qup->icc&&errno&&errno!=ENOENT&&errno!=ENODEV){
		r=errno;
		goto fail;
	}
	qup->resources=true;
	return 0;
	fail:
	qup_drop_resources(qup);
	return r;
}

void qup_resources_put(qup_device*qup){
	if(!qup)return;
	if(qup->clocks_on)qup_disable(qup);
	qup_drop_resources(qup);
}

int qup_enable(qup_device*qup){
	int r;
	if(!qup)return EINVAL;
	if(!qup->resources)return EINVAL;
	if(qup->clocks_on)return 0;
	if((r=clk_prepare_enable(qup->core_clk))!=0)return r;
	if((r=clk_prepare_enable(qup->iface_clk))!=0){
		clk_disable_unprepare(qup->core_clk);
		return r;
	}
	qup->clocks_on=true;
	return 0;
}

void qup_disable(qup_device*qup){
	if(!qup||!qup->clocks_on)return;
	clk_disable_unprepare(qup->iface_clk);
	clk_disable_unprepare(qup->core_clk);
	qup->clocks_on=false;
}

bool qup_register_valid(const qup_device*qup,unsigned reg){
	if(!qup||!qup->base)return false;
	return reg<=qup->size&&qup->size-reg>=sizeof(uint32_t);
}

uint32_t qup_read(const qup_device*qup,unsigned reg){
	if(!qup_register_valid(qup,reg)){
		errno=ERANGE;
		return 0;
	}
	return mmio_read32(qup->base+reg);
}

void qup_write(const qup_device*qup,unsigned reg,uint32_t value){
	if(!qup_register_valid(qup,reg)){
		errno=ERANGE;
		return;
	}
	mmio_write32(qup->base+reg,value);
}

int qup_wait_state(
	qup_device*qup,uint32_t req_state,uint32_t mask,uint64_t deadline_ms
){
	uint32_t state;
	if(!qup||!qup->variant)return EINVAL;
	if(!qup_register_valid(qup,qup->variant->regs->state))return ERANGE;
	do{
		state=qup_read(qup,qup->variant->regs->state);
		if((state&QUP_STATE_VALID)&&(state&mask)==req_state)return 0;
		if(timer_read_milliseconds()>=deadline_ms)break;
		task_msleep(1);
	}while(true);
	return ETIMEDOUT;
}

int qup_wait_valid(qup_device*qup,uint64_t deadline_ms){
	return qup_wait_state(qup,0,0,deadline_ms);
}

int qup_set_state(qup_device*qup,uint32_t state,uint64_t deadline_ms){
	int r;
	if(!qup||(state&~QUP_STATE_MASK))return EINVAL;
	if((r=qup_wait_valid(qup,deadline_ms))!=0)return r;
	qup_write(qup,qup->variant->regs->state,state&QUP_STATE_MASK);
	return qup_wait_state(qup,state&QUP_STATE_MASK,QUP_STATE_MASK,deadline_ms);
}

int qup_reset(qup_device*qup,uint64_t deadline_ms){
	int r;
	if(!qup||!qup->variant)return EINVAL;
	/* Resetting a block without its clocks would hang the state poll. */
	if(!qup->clocks_on)return EIO;
	qup_write(qup,qup->variant->regs->sw_reset,1);
	r=qup_wait_state(qup,QUP_RESET_STATE,QUP_STATE_MASK,deadline_ms);
	if(r==ERANGE)return r;
	return r;
}

int qup_fifo_decode(const qup_device*qup,qup_fifo_geometry*geometry){
	uint32_t mode;
	unsigned out_block,in_block,out_fifo,in_fifo;
	if(!qup||!geometry||!qup->variant)return EINVAL;
	if(!qup_register_valid(qup,qup->variant->regs->io_mode))return ERANGE;
	mode=qup_read(qup,qup->variant->regs->io_mode);
	out_block=QUP_OUTPUT_BLOCK(mode);
	in_block=QUP_INPUT_BLOCK(mode);
	out_fifo=QUP_OUTPUT_FIFO(mode);
	in_fifo=QUP_INPUT_FIFO(mode);
	if(out_block>=ARRAY_SIZE(qup_block_sizes)||
		in_block>=ARRAY_SIZE(qup_block_sizes))return EIO;
	geometry->out_block=qup_block_sizes[out_block];
	geometry->in_block=qup_block_sizes[in_block];
	geometry->out_fifo=geometry->out_block*(2U<<out_fifo);
	geometry->in_fifo=geometry->in_block*(2U<<in_fifo);
	return 0;
}

int qup_set_bandwidth(qup_device*qup,uint64_t rate_hz,unsigned bus_width){
	uint64_t bytes;
	if(!qup||!rate_hz||!bus_width)return EINVAL;
	if(rate_hz>(uint64_t)UINT32_MAX*1000U/bus_width)return EOVERFLOW;
	/* Linux Bps_to_icc(): one kilobyte per second per 1000 bytes/s. */
	bytes=rate_hz*bus_width;
	if(!qup->icc)return 0;
	return icc_set_bw(qup->icc,0,(uint32_t)((bytes+999U)/1000U));
}
