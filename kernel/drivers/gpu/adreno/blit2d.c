/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"exec.h"
#include<errno.h>
#include<string.h>

static unsigned bytes(enum adreno_2d_format format){
	return format==ADRENO_2D_RGBA8888?4U:format==ADRENO_2D_RGB565?2U:0U;
}
static bool surface_valid(const adreno_2d_surface*s,unsigned x,unsigned y,unsigned w,unsigned h,bool source){
	unsigned bpp=bytes(s->format);
	uint64_t minimum;
	if(!bpp||!w||!h||!s->width||!s->height||s->width>16384U||s->height>16384U||
		x>s->width||w>s->width-x||y>s->height||h>s->height-y||
		(s->iova&63U)||s->iova>UINT64_MAX-s->size||
		(s->stride&(source?127U:63U))||s->stride<(uint64_t)s->width*bpp||s->stride>0x1fffc0U)return false;
	minimum=(uint64_t)(s->height-1U)*s->stride+(uint64_t)s->width*bpp;
	return minimum<=s->size;
}
typedef struct emitter{uint32_t words[128];unsigned count;}emitter;
static void emit(emitter*out,uint32_t word){out->words[out->count++]=word;}
static void event(emitter*out,uint32_t value){
	emit(out,adreno_pkt7(AD_CP_EVENT,1U));emit(out,value);
}
static void flush(emitter*out,bool invalidate){
	/*
	 * Compute waves end without waiting or cleaning (skip_post_flush). What
	 * they wrote must leave UCHE before the blitter writes beside it, or it
	 * lands on the blit's result later.
	 */
	if(invalidate){
		emit(out,adreno_pkt7(AD_CP_WAIT_IDLE,0U));
		event(out,0x32U);
	}
	event(out,0x21U);event(out,0x20U);
	if(invalidate){event(out,0x19U);event(out,0x18U);event(out,0x33U);}
	event(out,1U);event(out,0x35U);event(out,1U);
}
static void reg(emitter*out,uint32_t address,uint32_t value){
	emit(out,adreno_pkt4(address,1U));emit(out,value);
}
static void reg64(emitter*out,uint32_t address,uint64_t value){
	emit(out,adreno_pkt4(address,2U));emit(out,(uint32_t)value);emit(out,(uint32_t)(value>>32));
}
int adreno_2d_validate(const adreno_2d_op*op){
	if(!op)return EINVAL;
	bool fill=op->opcode==ADRENO_2D_FILL;
	if((unsigned)op->opcode>ADRENO_2D_CONVERT||!surface_valid(&op->dst,op->dx,op->dy,op->dw,op->dh,false))return EINVAL;
	if(!fill){
		if(!surface_valid(&op->src,op->sx,op->sy,op->sw,op->sh,true))return EINVAL;
		if(op->opcode!=ADRENO_2D_SCALE&&(op->sw!=op->dw||op->sh!=op->dh))return ENOTSUP;
		if(op->opcode==ADRENO_2D_COPY&&op->src.format!=op->dst.format)return ENOTSUP;
		if(op->src.iova<op->dst.iova+op->dst.size&&op->dst.iova<op->src.iova+op->src.size)return ENOTSUP;
	}
	return 0;
}
int adreno_2d_emit(const adreno_2d_op*op,uint32_t*words,unsigned capacity,unsigned*count){
	emitter out={0};
	uint32_t format,control,src_format;
	if(!op||!words||!count)return EINVAL;
	*count=0;
	int error=adreno_2d_validate(op);
	if(error)return error;
	bool fill=op->opcode==ADRENO_2D_FILL;
	format=op->dst.format==ADRENO_2D_RGBA8888?0x30U:0xeU;
	control=(format<<8)|(15U<<20)|(fill?BIT(7):0U);
	emit(&out,adreno_pkt7(AD_CP_THREAD,1U));emit(&out,BIT(27)|1U);
	flush(&out,true);
	emit(&out,adreno_pkt7(0x65U,1U));emit(&out,12U);
	emit(&out,adreno_pkt7(AD_CP_WAIT_IDLE,0U));
	reg(&out,0x88e5U,0U);
	reg(&out,0x8500U,control);
	reg(&out,0x8c00U,control);
	reg(&out,0x8c01U,0U);
	reg(&out,0xa9bfU,(format<<3)|(15U<<12));
	reg(&out,0xb2d2U,1U<<29);
	reg(&out,0x8c17U,format);
	reg64(&out,0x8c18U,op->dst.iova);
	reg(&out,0x8c1aU,op->dst.stride>>6);
	reg(&out,0x8505U,op->dx|(op->dy<<16));
	reg(&out,0x8506U,(op->dx+op->dw-1U)|((op->dy+op->dh-1U)<<16));
	if(fill){
		reg(&out,0x8c2cU,(op->argb>>16)&255U);
		reg(&out,0x8c2dU,(op->argb>>8)&255U);
		reg(&out,0x8c2eU,op->argb&255U);
		reg(&out,0x8c2fU,op->argb>>24);
	}else{
		src_format=op->src.format==ADRENO_2D_RGBA8888?0x30U:0xeU;
		reg(&out,0xb2c0U,src_format|BIT(20)|BIT(22));
		reg(&out,0xb2c1U,op->src.width|(op->src.height<<15));
		reg64(&out,0xb2c2U,op->src.iova);
		reg(&out,0xb2c4U,op->src.stride<<3);
		reg64(&out,0xb2caU,0U);
		reg(&out,0xb2ccU,0U);
		reg(&out,0x8501U,op->sx<<8);
		reg(&out,0x8502U,(op->sx+op->sw-1U)<<8);
		reg(&out,0x8503U,op->sy<<8);
		reg(&out,0x8504U,(op->sy+op->sh-1U)<<8);
	}
	emit(&out,adreno_pkt7(AD_CP_BLIT,1U));emit(&out,3U);
	flush(&out,false);
	emit(&out,adreno_pkt7(AD_CP_WAIT_IDLE,0U));
	if(out.count>capacity)return ENOSPC;
	memcpy(words,out.words,out.count*4U);
	*count=out.count;
	return 0;
}
