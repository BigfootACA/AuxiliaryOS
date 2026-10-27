/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<compress.h>
#include<errno.h>
#include<stdlib.h>
#include<stdint.h>
#include"../compress/internal.h"
#include"upstream/C/LzmaDec.h"

#define LZMA_HEADER_SIZE 13

typedef union lzma_block{
	uint64_t align[2];
	size_t size;
}lzma_block;

typedef struct lzma_alloc{
	ISzAlloc vt;
	size_t used,limit,window;
	bool limit_hit;
}lzma_alloc;

typedef struct lzma_context{
	CLzmaDec decoder;
	lzma_alloc alloc;
	uint8_t hdr[LZMA_HEADER_SIZE];
	size_t hdr_len;
	uint64_t output_size,total_out;
	bool started;
	bool ended;
}lzma_context;

static void*lzma_alloc_alloc(ISzAllocPtr allocator,size_t size){
	lzma_alloc*alloc=(lzma_alloc*)(void*)allocator;
	lzma_block*block;
	if(!size)return NULL;
	if(size>alloc->window||!compressor_memory_fits(alloc->used,alloc->limit,size)){
		alloc->limit_hit=true;
		return NULL;
	}
	block=malloc(sizeof(*block)+size);
	if(!block)return NULL;
	block->size=size;
	alloc->used+=size;
	return block+1;
}

static void lzma_alloc_free(ISzAllocPtr allocator,void*address){
	lzma_alloc*alloc=(lzma_alloc*)(void*)allocator;
	lzma_block*block;
	if(!address)return;
	block=(lzma_block*)address-1;
	if(block->size>alloc->used){alloc->limit_hit=true;return;}
	alloc->used-=block->size;
	free(block);
}

static uint32_t lzma_le32(const uint8_t*b){
	return (uint32_t)b[0]|(uint32_t)b[1]<<8|(uint32_t)b[2]<<16|
		(uint32_t)b[3]<<24;
}

static uint64_t get_le64(const uint8_t*b){
	return (uint64_t)lzma_le32(b)|(uint64_t)lzma_le32(b+4)<<32;
}

static size_t lzma_memory(compressor_operation op){
	(void)op;
	return sizeof(lzma_context);
}

static int lzma_error(SRes result,lzma_context*context){
	if(context&&context->alloc.limit_hit)return EFBIG;
	switch(result){
		case SZ_OK:return 0;
		case SZ_ERROR_MEM:return ENOMEM;
		case SZ_ERROR_DATA:
		case SZ_ERROR_OUTPUT_EOF:
		case SZ_ERROR_INPUT_EOF:return EBADMSG;
		case SZ_ERROR_UNSUPPORTED:return ENOTSUP;
		case SZ_ERROR_PARAM:return EINVAL;
		default:return EIO;
	}
}

static int lzma_open(void**out,compressor_operation op,int window_bits,int level,
	size_t window_limit,size_t memory_limit,const void*dictionary,
	size_t dictionary_size
){
	lzma_context*context;
	(void)window_bits;
	(void)level;
	(void)dictionary;
	(void)dictionary_size;
	if(!out)return EINVAL;
	*out=NULL;
	if(op!=COMPRESSOR_OP_DECOMPRESS)return ENOTSUP;
	context=calloc(1,sizeof(*context));
	if(!context)return ENOMEM;
	context->alloc.vt.Alloc=lzma_alloc_alloc;
	context->alloc.vt.Free=lzma_alloc_free;
	context->alloc.limit=memory_limit;
	context->alloc.window=window_limit;
	LzmaDec_Construct(&context->decoder);
	*out=context;
	return 0;
}

static int lzma_start(lzma_context*context){
	CLzmaProps props;
	SRes result;
	int r;
	result=LzmaProps_Decode(&props,context->hdr,LZMA_PROPS_SIZE);
	if((r=lzma_error(result,context)))return r;
	if(props.dicSize>context->alloc.window)return EFBIG;
	result=LzmaDec_Allocate(&context->decoder,context->hdr,LZMA_PROPS_SIZE,
		&context->alloc.vt);
	if((r=lzma_error(result,context)))return r;
	LzmaDec_Init(&context->decoder);
	context->output_size=get_le64(context->hdr+5);
	context->started=true;
	return 0;
}

static int lzma_process(void*data,compressor_io*io,compressor_step*step,bool*end){
	lzma_context*context=data;
	if(!context||!io||!step||!end)return EINVAL;
	while(context->hdr_len<LZMA_HEADER_SIZE&&io->input_used<io->input_size)
		context->hdr[context->hdr_len++]=
			((const uint8_t*)io->input)[io->input_used++];
	if(context->hdr_len<LZMA_HEADER_SIZE){
		*step=COMPRESSOR_STEP_INPUT;
		return 0;
	}
	if(!context->started){
		int r=lzma_start(context);
		if(r)return r;
	}
	for(;;){
		size_t in_avail=io->input_size-io->input_used;
		size_t out_avail=io->output_size-io->output_used;
		size_t in_size=in_avail,out_size=out_avail;
		uint64_t left=UINT64_MAX;
		ELzmaFinishMode finish_mode=LZMA_FINISH_ANY;
		ELzmaStatus status;
		SRes result;
		int r;
		if(context->output_size!=UINT64_MAX){
			if(context->total_out>context->output_size)return EBADMSG;
			left=context->output_size-context->total_out;
			if(left<(uint64_t)out_size)out_size=(size_t)left;
			if((uint64_t)out_size==left)finish_mode=LZMA_FINISH_END;
		}
		result=LzmaDec_DecodeToBuf(&context->decoder,
			out_size?(uint8_t*)io->output+io->output_used:NULL,&out_size,
			in_size?(const uint8_t*)io->input+io->input_used:NULL,&in_size,
			finish_mode,&status);
		io->input_used+=in_size;
		io->output_used+=out_size;
		context->total_out+=out_size;
		if((r=lzma_error(result,context)))return r;
		if(status==LZMA_STATUS_FINISHED_WITH_MARK){
			if(context->output_size!=UINT64_MAX&&
				context->total_out!=context->output_size)return EBADMSG;
			context->ended=true;
			*end=true;
			*step=COMPRESSOR_STEP_INPUT;
			return 0;
		}
		if(status==LZMA_STATUS_MAYBE_FINISHED_WITHOUT_MARK&&
			context->output_size!=UINT64_MAX&&
			context->total_out==context->output_size){
			context->ended=true;
			*end=true;
			*step=COMPRESSOR_STEP_INPUT;
			return 0;
		}
		if(in_size||out_size){
			if(io->output_used>=io->output_size){
				*step=COMPRESSOR_STEP_OUTPUT;
				return 0;
			}
			if(io->input_used>=io->input_size){
				*step=COMPRESSOR_STEP_INPUT;
				return 0;
			}
			continue;
		}
		if(io->output_used>=io->output_size)*step=COMPRESSOR_STEP_OUTPUT;
		else if(io->input_used>=io->input_size)*step=COMPRESSOR_STEP_INPUT;
		else return EIO;
		return 0;
	}
}

static int lzma_finish(void*data,compressor_io*io,compressor_step*step,bool*end){
	lzma_context*context=data;
	(void)io;
	if(!context||!step||!end)return EINVAL;
	if(!context->ended)return EBADMSG;
	*end=true;
	*step=COMPRESSOR_STEP_DONE;
	return 0;
}

static void lzma_close(void*data){
	lzma_context*context=data;
	if(!context)return;
	LzmaDec_Free(&context->decoder,&context->alloc.vt);
	free(context);
}

static const compressor_codec_ops lzma_ops={
	.open=lzma_open,
	.process=lzma_process,
	.finish=lzma_finish,
	.close=lzma_close,
};

static const compressor_codec lzma_codec={
	.abi=COMPRESSOR_CODEC_ABI,
	.name="lzma",
	.priority=10,
	.capabilities=COMPRESSOR_CAP_DECOMPRESS,
	.memory=lzma_memory,
	.ops=&lzma_ops,
};

int compressor_lzma_register(void){
	int r=compressor_codec_register(&lzma_codec);
	return r==EEXIST?0:r;
}
