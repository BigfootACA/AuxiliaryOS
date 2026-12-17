/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"paint.h"
#include"shaders/paint-0.h"
#include"shaders/paint-1.h"
#include"shaders/paint-2.h"
#include"shaders/paint-3.h"
#include"shaders/paint-4.h"
#include"shaders/paint-6.h"
#include"shaders/paint-7.h"
#include"shaders/paint-8.h"
#include"shaders/paint-10.h"
#include"shaders/paint-11.h"
#include"shaders/paint-12.h"
#include"shaders/paint-13.h"
#include"shaders/paint-14.h"
#include"shaders/gen6/paint-0.h"
#include"shaders/gen6/paint-1.h"
#include"shaders/gen6/paint-2.h"
#include"shaders/gen6/paint-3.h"
#include"shaders/gen6/paint-4.h"
#include"shaders/gen6/paint-6.h"
#include"shaders/gen6/paint-7.h"
#include"shaders/gen6/paint-8.h"
#include"shaders/gen6/paint-10.h"
#include"shaders/gen6/paint-11.h"
#include"shaders/gen6/paint-12.h"
#include"shaders/gen6/paint-13.h"
#include"shaders/gen6/paint-14.h"
#include"shaders/gen7/paint-0.h"
#include"shaders/gen7/paint-1.h"
#include"shaders/gen7/paint-2.h"
#include"shaders/gen7/paint-3.h"
#include"shaders/gen7/paint-4.h"
#include"shaders/gen7/paint-6.h"
#include"shaders/gen7/paint-7.h"
#include"shaders/gen7/paint-8.h"
#include"shaders/gen7/paint-10.h"
#include"shaders/gen7/paint-11.h"
#include"shaders/gen7/paint-12.h"
#include"shaders/gen7/paint-13.h"
#include"shaders/gen7/paint-14.h"

static const adreno_shader*const programs[GFX2D_OP_COUNT]={
	&adreno_paint_0,&adreno_paint_1,&adreno_paint_2,&adreno_paint_3,&adreno_paint_4,
	&adreno_paint_1,&adreno_paint_6,&adreno_paint_7,&adreno_paint_8,&adreno_paint_6,
	&adreno_paint_10,&adreno_paint_11,&adreno_paint_12,&adreno_paint_13,&adreno_paint_14,
};
static const adreno_shader*const gen6[GFX2D_OP_COUNT]={
	&adreno_gen6_paint_0,&adreno_gen6_paint_1,&adreno_gen6_paint_2,&adreno_gen6_paint_3,&adreno_gen6_paint_4,
	&adreno_gen6_paint_1,&adreno_gen6_paint_6,&adreno_gen6_paint_7,&adreno_gen6_paint_8,&adreno_gen6_paint_6,
	&adreno_gen6_paint_10,&adreno_gen6_paint_11,&adreno_gen6_paint_12,&adreno_gen6_paint_13,&adreno_gen6_paint_14,
};
static const adreno_shader*const gen7[GFX2D_OP_COUNT]={
	&adreno_gen7_paint_0,&adreno_gen7_paint_1,&adreno_gen7_paint_2,&adreno_gen7_paint_3,&adreno_gen7_paint_4,
	&adreno_gen7_paint_1,&adreno_gen7_paint_6,&adreno_gen7_paint_7,&adreno_gen7_paint_8,&adreno_gen7_paint_6,
	&adreno_gen7_paint_10,&adreno_gen7_paint_11,&adreno_gen7_paint_12,&adreno_gen7_paint_13,&adreno_gen7_paint_14,
};
static const adreno_shader*const*library(unsigned isa){
	return isa==6U?gen6:isa==7U?gen7:isa==0U?programs:NULL;
}

size_t adreno_paint_library_size(unsigned isa){
	const adreno_shader*const*programs=library(isa);
	size_t size=0;
	if(!programs)return 0;
	for(unsigned i=0;i<GFX2D_OP_COUNT;i++){
		bool duplicate=false;
		for(unsigned j=0;j<i;j++)if(programs[i]==programs[j])duplicate=true;
		if(!duplicate)size+=round_up(programs[i]->size,128U);
	}
	return size;
}

void adreno_paint_library_copy(unsigned isa,void*cpu,uint32_t offsets[GFX2D_OP_COUNT]){
	const adreno_shader*const*programs=library(isa);
	size_t size=0;
	if(!programs||!cpu||!offsets)return;
	for(unsigned i=0;i<GFX2D_OP_COUNT;i++){
		unsigned j;
		for(j=0;j<i;j++)if(programs[i]==programs[j])break;
		if(j<i){offsets[i]=offsets[j];continue;}
		offsets[i]=size;
		memcpy((uint8_t*)cpu+size,programs[i]->code,programs[i]->size);
		size+=round_up(programs[i]->size,128U);
	}
}

size_t adreno_paint_temporary_size(const gfx2d_op*op){
	if(op->cmd.op!=GFX2D_SHADOW)return 0;
	unsigned radius=((uint32_t)op->cmd.paint.blur+65535U)/65536U;
	return ((size_t)op->cmd.to.w*2U+2U*radius)*(op->cmd.to.h+2U*radius)*4U;
}

static int format(color_format value,bool mask,uint32_t*out){
	if(value==FORMAT_BGRA8888)*out=0;
	else if(value==FORMAT_RGBA8888)*out=1;
	else if(mask&&value==FORMAT_A8)*out=2;
	else return ENOTSUP;
	return 0;
}

int adreno_paint_check(const gfx2d_op*op){
	uint32_t value;
	int error=gfx2d_validate(op);
	if(error)return error;
	if(gfx_bo_alias(op->src,op->dst)||op->dst->width>16384||op->dst->height>16384||
		(op->dst->stride&3U)||(op->src&&(op->src->stride&3U)&&op->cmd.op!=GFX2D_MASK))return ENOTSUP;
	if((error=format(op->dst->format,false,&value)))return error;
	if (op->src &&
	    (op->src->format == FORMAT_BGR565 ||
	     op->src->format == FORMAT_RGB565) &&
	    op->cmd.op != GFX2D_CONVERT)
		return ENOTSUP;
	if(op->src&&op->src->format!=FORMAT_BGR565&&op->src->format!=FORMAT_RGB565)
		return format(op->src->format,op->cmd.op==GFX2D_MASK,&value);
	return 0;
}

static int paint_emit(const gfx2d_op*op,uint64_t shader,const adreno_paint_addresses*addresses,
	unsigned width,unsigned height,unsigned masks,
	uint32_t*words,unsigned capacity,unsigned*count,adreno_compute_state*state){
	uint32_t params[16]={0},output[ADRENO_PAINT_WORDS];
	adreno_compute_state pending=state?*state:(adreno_compute_state){0};
	adreno_compute_state*cache=state?&pending:NULL;
	unsigned first=0,second=0,third=0;
	int error;
	if(!op||!addresses||!words||!count)return EINVAL;
	*count=0;
	const adreno_shader*const*programs=library(addresses->isa);
	if(!programs)return EINVAL;
	if(!masks||masks>64U||(masks>1U&&op->cmd.op!=GFX2D_MASK))return EINVAL;
	if((error=adreno_paint_check(op)))return error;
	if((addresses->destination&3U)||(addresses->command&3U)||!addresses->destination||!addresses->command||
		(op->src&&(!addresses->source||(addresses->source&3U)))||
		(op->cmd.op==GFX2D_SHADOW&&(!addresses->temporary||(addresses->temporary&3U))))return EINVAL;
	if((error=format(op->dst->format,false,&params[11])))return error;
	if(op->src){
		if(op->src->format==FORMAT_BGR565)params[10]=3;
		else if(op->src->format==FORMAT_RGB565)params[10]=4;
		else if((error=format(op->src->format,op->cmd.op==GFX2D_MASK,&params[10])))return error;
	}
	params[0]=addresses->source,params[1]=addresses->source>>32;
	params[2]=addresses->destination,params[3]=addresses->destination>>32;
	params[4]=addresses->command,params[5]=addresses->command>>32;
	params[6]=addresses->temporary,params[7]=addresses->temporary>>32;
	params[8]=op->src?op->src->stride:0,params[9]=op->dst->stride;
	if(op->cmd.op==GFX2D_ARC)for(unsigned end=0;end<2;end++){
		int32_t point[2];
		gfx2d_arc_cap(&op->cmd.paint,end,point);
		params[12+end*2]=point[0],params[13+end*2]=point[1];
	}
	const adreno_shader*program=programs[op->cmd.op];
	unsigned x=program->local_x,y=program->local_y;
	if(!x||!y)return EINVAL;
	unsigned w=(width+x-1U)/x,h=(height+y-1U)/y;
	if(op->cmd.op==GFX2D_SHADOW){
		unsigned radius=((uint32_t)op->cmd.paint.blur+65535U)/65536U;
		error=adreno_compute_emit_grid_cached(program,shader,addresses->scratch,addresses->lpac,params,
			(op->cmd.to.w+radius*2U+x-1U)/x,(op->cmd.to.h+radius*2U+y-1U)/y,1,
			output,ARRAY_SIZE(output),&first,cache);
		if(error)return error;
		if(cache)cache->skip_pre_sync=false;
		params[12]=1;
		error=adreno_compute_emit_grid_cached(program,shader,addresses->scratch,addresses->lpac,params,
			w,(op->cmd.to.h+radius*2U+y-1U)/y,1,output+first,ARRAY_SIZE(output)-first,&second,cache);
		if(error)return error;
		if(cache)cache->skip_pre_sync=false;
		params[12]=2;
		error=adreno_compute_emit_grid_cached(program,shader,addresses->scratch,addresses->lpac,params,w,h,1,
			output+first+second,ARRAY_SIZE(output)-first-second,&third,cache);
	}else error=adreno_compute_emit_grid_cached(program,shader,addresses->scratch,addresses->lpac,params,w,h,masks,
		output,ARRAY_SIZE(output),&first,cache);
	if(error)return error;
	if(first+second+third>capacity)return ENOSPC;
	memcpy(words,output,(first+second+third)*4U);
	*count=first+second+third;
	if(state)*state=pending;
	return 0;
}

int adreno_paint_emit_cached(const gfx2d_op*op,uint64_t shader,const adreno_paint_addresses*addresses,
	uint32_t*words,unsigned capacity,unsigned*count,adreno_compute_state*state){
	if(!op)return EINVAL;
	return paint_emit(op,shader,addresses,op->cmd.to.w,op->cmd.to.h,1,words,capacity,count,state);
}

int adreno_paint_emit_masks(const gfx2d_op*op,uint64_t shader,const adreno_paint_addresses*addresses,
	unsigned width,unsigned height,unsigned masks,
	uint32_t*words,unsigned capacity,unsigned*count,adreno_compute_state*state){
	_Static_assert(offsetof(struct gfx2d_cmd,paint)==16U*4U,"mask shader command stride");
	if(!op||op->cmd.op!=GFX2D_MASK||width<op->cmd.to.w||height<op->cmd.to.h||
		width>16384U||height>16384U)return EINVAL;
	return paint_emit(op,shader,addresses,width,height,masks,words,capacity,count,state);
}

int adreno_paint_emit(const gfx2d_op*op,uint64_t shader,const adreno_paint_addresses*addresses,
	uint32_t*words,unsigned capacity,unsigned*count){
	return adreno_paint_emit_cached(op,shader,addresses,words,capacity,count,NULL);
}
