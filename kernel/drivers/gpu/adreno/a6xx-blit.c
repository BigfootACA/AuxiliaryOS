/* SPDX-License-Identifier: GPL-2.0-only */
#include"a6xx.h"

typedef struct emitter{uint32_t words[256];unsigned count;}emitter;
static void word(emitter*out,uint32_t value){out->words[out->count++]=value;}
static void reg(emitter*out,uint32_t offset,uint32_t value){
	word(out,adreno_pkt4(offset,1U));word(out,value);
}
static void reg64(emitter*out,uint32_t offset,uint64_t value){
	word(out,adreno_pkt4(offset,2U));word(out,(uint32_t)value);word(out,(uint32_t)(value>>32));
}
static void event(emitter*out,unsigned value){
	word(out,adreno_pkt7(AD_CP_EVENT,1U));word(out,value);
}
static void timestamp(emitter*out,unsigned value,uint64_t address){
	word(out,adreno_pkt7(AD_CP_EVENT,4U));word(out,value|BIT(30));
	word(out,(uint32_t)address);word(out,(uint32_t)(address>>32));word(out,0U);
}
static void flush(emitter*out,uint64_t scratch,bool invalidate){
	timestamp(out,0x1dU,scratch);timestamp(out,0x1cU,scratch);timestamp(out,4U,scratch);
	if(invalidate){event(out,0x19U);event(out,0x18U);event(out,0x31U);}
	word(out,adreno_pkt7(AD_CP_WAIT_IDLE,0U));
}
static void setup(emitter*out,uint64_t scratch,uint32_t ccu){
	flush(out,scratch,true);
	word(out,adreno_pkt7(0x65U,1U));word(out,12U);
	reg(out,0x8e07U,ccu);
}
static void checkpoint(emitter*out,adreno_exec*exec,uint32_t value){
	if(!exec->config->checkpoints)return;
	uint64_t address=exec->config->memstore.iova+ADRENO_CHECKPOINT_OFFSET;
	word(out,adreno_pkt7(0x3dU,3U));word(out,address);word(out,address>>32);word(out,value);
	word(out,adreno_pkt7(0x12U,0U));
}
static void blit_mode(emitter*out,uint32_t mask,bool on){
	if(!mask)return;
	word(out,adreno_pkt7(AD_CP_WAIT_IDLE,0U));
	word(out,adreno_pkt7(0x21U,3U));word(out,0x8e04U);
	word(out,~mask);word(out,on?mask:0U);
}
int adreno_gen6_2d_emit(adreno_exec*exec,const adreno_2d_op*op,uint32_t*words,
	unsigned capacity,unsigned*count){
	emitter out={0};
	int error;
	if(!exec||!exec->config||!op||!words||!count)return EINVAL;
	*count=0;
	if((error=adreno_2d_validate(op)))return error;
	bool fill=op->opcode==ADRENO_2D_FILL;
	uint64_t limit=exec->config->info->iova_max;
	if(op->dst.iova+op->dst.size-1U>limit||
		(!fill&&op->src.iova+op->src.size-1U>limit))return ERANGE;
	uint32_t format=op->dst.format==ADRENO_2D_RGBA8888?0x30U:0xeU;
	uint32_t control=(15U<<20)|(fill?BIT(7):0U)|(format<<8);
	checkpoint(&out,exec,op->checkpoint|1U);
	setup(&out,exec->config->memstore.iova+16U,exec->config->info->ccu_cntl);
	reg(&out,0x8c00U,control);
	reg(&out,0x8c01U,0U);
	reg(&out,0xacc0U,(format<<3)|(15U<<12));
	reg(&out,0x8400U,control);
	reg64(&out,0x8c18U,op->dst.iova);
	reg(&out,0x8c1aU,op->dst.stride>>6);
	reg(&out,0x8c17U,format);
	if(fill){
		reg(&out,0x8c2cU,(op->argb>>16)&255U);
		reg(&out,0x8c2dU,(op->argb>>8)&255U);
		reg(&out,0x8c2eU,op->argb&255U);
		reg(&out,0x8c2fU,op->argb>>24);
	}else{
		uint32_t source=op->src.format==ADRENO_2D_RGBA8888?0x30U:0xeU;
		reg(&out,0xb4c0U,source|BIT(20)|BIT(22));
		reg(&out,0xb4c1U,op->src.width|(op->src.height<<15));
		reg64(&out,0xb4c2U,op->src.iova);
		reg(&out,0xb4c4U,op->src.stride<<3);
		reg64(&out,0xb4caU,0U),reg(&out,0xb4ccU,0U);
		reg(&out,0x8401U,op->sx<<8);
		reg(&out,0x8402U,(op->sx+op->sw-1U)<<8);
		reg(&out,0x8403U,op->sy<<8);
		reg(&out,0x8404U,(op->sy+op->sh-1U)<<8);
	}
	reg(&out,0x8405U,op->dx|(op->dy<<16));
	reg(&out,0x8406U,(op->dx+op->dw-1U)|((op->dy+op->dh-1U)<<16));
	reg(&out,0x840aU,op->dx|(op->dy<<16));
	reg(&out,0x840bU,(op->dx+op->dw-1U)|((op->dy+op->dh-1U)<<16));
	checkpoint(&out,exec,op->checkpoint|2U);
	blit_mode(&out,exec->config->info->blit_eco,true);
	checkpoint(&out,exec,op->checkpoint|3U);
	word(&out,adreno_pkt7(AD_CP_BLIT,1U));word(&out,3U);
	checkpoint(&out,exec,op->checkpoint|4U);
	blit_mode(&out,exec->config->info->blit_eco,false);
	flush(&out,exec->config->memstore.iova+16U,false);
	checkpoint(&out,exec,op->checkpoint|5U);
	if(out.count>capacity)return ENOSPC;
	memcpy(words,out.words,out.count*4U);
	*count=out.count;
	return 0;
}
