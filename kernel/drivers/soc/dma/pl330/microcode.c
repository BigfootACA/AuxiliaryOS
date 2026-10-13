/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ARM PL330 DMA controller. Instruction encodings and configuration probing
 * follow Linux mainline drivers/dma/pl330.c.
 */

#include"pl330.h"

int pl330_emit8(pl330_builder*b,uint8_t value){
	if(unlikely(!b||b->offset>=PL330_MCODE_SIZE))return E2BIG;
	if(b->code)b->code[b->offset]=value;
	b->offset++;
	return 0;
}

static int pl330_emit2(pl330_builder*b,uint8_t first,uint8_t second){
	int r;
	if((r=pl330_emit8(b,first))!=0)return r;
	return pl330_emit8(b,second);
}

int pl330_emit_mov(pl330_builder*b,uint8_t reg,uint32_t value){
	int r;
	if(b->offset>PL330_MCODE_SIZE-6U)return E2BIG;
	if((r=pl330_emit8(b,PL330_CMD_MOV))!=0)return r;
	if((r=pl330_emit8(b,reg))!=0)return r;
	for(unsigned i=0;i<4U;i++)if((r=pl330_emit8(
		b,(uint8_t)(value>>(i*8U))))!=0)return r;
	return 0;
}

int pl330_emit_lp(pl330_builder*b,unsigned loop,unsigned count){
	if(!count||count>256U)return EINVAL;
	return pl330_emit2(b,(uint8_t)(PL330_CMD_LP|(loop?BIT(1):0)),(uint8_t)(count-1U));
}

int pl330_emit_lpend(pl330_builder*b,unsigned loop,size_t jump,bool forever){
	uint8_t opcode=PL330_CMD_LPEND|(loop?BIT(2):0);
	if(!jump||jump>UINT8_MAX)return E2BIG;
	if(!forever)opcode|=BIT(4);
	return pl330_emit2(b,opcode,(uint8_t)jump);
}

static int pl330_emit_conditional(pl330_builder*b,uint8_t opcode,pl330_condition condition){
	if(condition==PL330_COND_SINGLE)opcode|=BIT(0);
	else if(condition==PL330_COND_BURST)opcode|=BIT(1)|BIT(0);
	return pl330_emit8(b,opcode);
}

int pl330_emit_peripheral(pl330_builder*b,uint8_t opcode,pl330_condition condition,unsigned request){
	if(request>=32U)return EINVAL;
	if(condition==PL330_COND_BURST)opcode|=BIT(1);
	return pl330_emit2(b,opcode,(uint8_t)(request<<3));
}

static unsigned pl330_width_exp(unsigned bytes){
	unsigned exp=0;
	while((1U<<exp)<bytes)exp++;
	return exp;
}

uint32_t pl330_ccr(pl330*d,const pl330_desc*desc,unsigned burst_len){
	unsigned exp=pl330_width_exp(desc->width);
	uint32_t ccr=0;
	if(desc->direction!=DMA_DEV_TO_MEM)ccr|=PL330_CC_SRC_INC;
	if(desc->direction!=DMA_MEM_TO_DEV)ccr|=PL330_CC_DST_INC;
	ccr|=(exp&7U)<<PL330_CC_SRC_SIZE_SHIFT;
	ccr|=(exp&7U)<<PL330_CC_DST_SIZE_SHIFT;
	ccr|=((burst_len-1U)&0xfU)<<PL330_CC_SRC_LEN_SHIFT;
	ccr|=((burst_len-1U)&0xfU)<<PL330_CC_DST_LEN_SHIFT;
	if(d->manager_ns)ccr|=PL330_CC_SRC_NS|PL330_CC_DST_NS;
	return ccr;
}

static int pl330_emit_transfer_once(pl330_builder*b,pl330*d,const pl330_desc*desc,pl330_condition condition){
	int r;
	if(desc->direction==DMA_MEM_TO_MEM){
		if((r=pl330_emit_conditional(b,PL330_CMD_LD,PL330_COND_ALWAYS))!=0)return r;
		if(d->needs_barriers&&(r=pl330_emit8(b,PL330_CMD_RMB))!=0)return r;
		if((r=pl330_emit_conditional(b,PL330_CMD_ST,PL330_COND_ALWAYS))!=0)return r;
		if(d->needs_barriers)return pl330_emit8(b,PL330_CMD_WMB);
		return 0;
	}
	if(!d->broken_no_flushp){
		r=pl330_emit_peripheral(b,PL330_CMD_FLUSHP,PL330_COND_SINGLE,desc->request);
		if(r)return r;
	}
	if((r=pl330_emit_peripheral(b,PL330_CMD_WFP,condition,desc->request))!=0)return r;
	if(desc->direction==DMA_MEM_TO_DEV){
		if((r=pl330_emit_conditional(b,PL330_CMD_LD,condition))!=0)return r;
		return pl330_emit_peripheral(b,PL330_CMD_STP,condition,desc->request);
	}
	if(desc->direction==DMA_DEV_TO_MEM){
		if((r=pl330_emit_peripheral(b,PL330_CMD_LDP,condition,desc->request))!=0)return r;
		return pl330_emit_conditional(b,PL330_CMD_ST,condition);
	}
	return ENOTSUP;
}

static int pl330_emit_burst_loops(pl330_builder*b,pl330*d,const pl330_desc*desc,uint64_t bursts,pl330_condition condition){
	while(bursts){
		uint64_t processed;
		unsigned outer=0,inner;
		size_t outer_start=0,inner_start;
		int r;
		if(bursts>=256ULL*256ULL)outer=inner=256U;
	else if(bursts>256U){
		outer=(unsigned)(bursts/256U);
		inner=256U;
	}else inner=(unsigned)bursts;
		if(outer){
			if((r=pl330_emit_lp(b,0,outer))!=0)return r;
			outer_start=b->offset;
		}
		if((r=pl330_emit_lp(b,1,inner))!=0)return r;
		inner_start=b->offset;
		if((r=pl330_emit_transfer_once(b,d,desc,condition))!=0)return r;
		if((r=pl330_emit_lpend(b,1,b->offset-inner_start,false))!=0)
			return r;
		if(outer&&(r=pl330_emit_lpend(b,0,b->offset-outer_start,false))!=0)return r;
		processed=(uint64_t)inner*(outer?:1U);
		bursts-=processed;
	}
	return 0;
}

int pl330_emit_linear_segment(pl330_builder*b,pl330*d,const pl330_desc*desc,const pl330_segment*segment){
	uint64_t burst_bytes=(uint64_t)desc->width*desc->burst_len;
	uint64_t bursts=segment->length/burst_bytes;
	size_t remaining=segment->length-(size_t)(bursts*burst_bytes);
	pl330_condition condition=desc->burst_len>1U?
		PL330_COND_BURST:PL330_COND_SINGLE;
	int r;
	if(segment->src>UINT32_MAX||segment->dst>UINT32_MAX||!segment->length||segment->length%desc->width)return EINVAL;
	if(d->periph_burst&&desc->direction!=DMA_MEM_TO_MEM)
		condition=PL330_COND_BURST;
	if((r=pl330_emit_mov(b,PL330_MOV_CCR,pl330_ccr(d,desc,desc->burst_len)))!=0)return r;
	if((r=pl330_emit_mov(b,PL330_MOV_SAR,(uint32_t)segment->src))!=0)return r;
	if((r=pl330_emit_mov(b,PL330_MOV_DAR,(uint32_t)segment->dst))!=0)return r;
	if((r=pl330_emit_burst_loops(b,d,desc,bursts,condition))!=0)return r;
	if(remaining){
		unsigned tail=(unsigned)(remaining/desc->width);
		if(!tail||tail>PL330_MAX_BURST)return EINVAL;
		if((r=pl330_emit_mov(b,PL330_MOV_CCR,pl330_ccr(d,desc,tail)))!=0)return r;
		if((r=pl330_emit_transfer_once(b,d,desc,desc->direction==DMA_MEM_TO_MEM?PL330_COND_ALWAYS:PL330_COND_BURST))!=0)return r;
	}
	return 0;
}

/* A cyclic period runs inside loop-counter 0, so it only consumes counter 1. */
int pl330_emit_period_data(pl330_builder*b,pl330*d,const pl330_desc*desc){
	uint64_t burst_bytes=(uint64_t)desc->width*desc->burst_len;
	uint64_t bursts=desc->period/burst_bytes;
	size_t remaining=desc->period-(size_t)(bursts*burst_bytes);
	pl330_condition condition=desc->burst_len>1U?
		PL330_COND_BURST:PL330_COND_SINGLE;
	int r;
	if(d->periph_burst)condition=PL330_COND_BURST;
	while(bursts){
		unsigned count,cycles=1;
		size_t start;
		if(bursts>256U){
			count=256U;
			cycles=(unsigned)MIN(bursts/256U,24ULL);
		}else count=(unsigned)bursts;
		if((r=pl330_emit_lp(b,1,count))!=0)return r;
		start=b->offset;
		for(unsigned i=0;i<cycles;i++)
			if((r=pl330_emit_transfer_once(b,d,desc,condition))!=0)return r;
		if((r=pl330_emit_lpend(b,1,b->offset-start,false))!=0)return r;
		bursts-=(uint64_t)count*cycles;
	}
	if(remaining){
		unsigned tail=(unsigned)(remaining/desc->width);
		if(!tail||tail>PL330_MAX_BURST)return EINVAL;
		if((r=pl330_emit_mov(b,PL330_MOV_CCR,pl330_ccr(d,desc,tail)))!=0)return r;
		if((r=pl330_emit_transfer_once(b,d,desc,PL330_COND_BURST))!=0)return r;
		if((r=pl330_emit_mov(b,PL330_MOV_CCR,pl330_ccr(d,desc,desc->burst_len)))!=0)return r;
	}
	return 0;
}
